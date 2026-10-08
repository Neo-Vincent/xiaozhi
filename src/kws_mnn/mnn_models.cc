#include "mnn_models.h"

#include <cstdio>
#include <cstring>

#include "MNN/Interpreter.hpp"
#include "MNN/Tensor.hpp"

namespace kws {
namespace {

bool IsIntType(const halide_type_t& t) { return t.code == halide_type_int; }

void CopyToDevice(MNN::Tensor* dev, const void* data, size_t bytes) {
  MNN::Tensor* host = MNN::Tensor::createHostTensorFromDevice(dev,
                                                              /*copyData=*/false);
  std::memcpy(host->host<uint8_t>(), data, bytes);
  dev->copyFromHostTensor(host);
  MNN::Tensor::destroy(host);
}

void CopyFromDevice(const MNN::Tensor* dev, void* data, size_t bytes) {
  MNN::Tensor* host = MNN::Tensor::createHostTensorFromDevice(dev,
                                                              /*copyData=*/true);
  std::memcpy(data, host->host<uint8_t>(), bytes);
  MNN::Tensor::destroy(host);
}

MNN::ScheduleConfig MakeConfig(int num_threads) {
  MNN::ScheduleConfig cfg;
  cfg.type = MNN_FORWARD_CPU;
  cfg.numThread = num_threads;
  cfg.backendConfig = nullptr;
  return cfg;
}

}  // namespace

// ------------------------------------------------------------------ Encoder
MnnEncoder::~MnnEncoder() {
  if (net_ && session_) {
    net_->releaseSession(session_);
  }
}

bool MnnEncoder::Init(const std::string& path, int num_threads) {
  net_.reset(MNN::Interpreter::createFromFile(path.c_str()),
             MNN::Interpreter::destroy);
  if (!net_) {
    std::fprintf(stderr, "[mnn] failed to create encoder from %s\n",
                 path.c_str());
    return false;
  }
  MNN::ScheduleConfig cfg = MakeConfig(num_threads);
  session_ = net_->createSession(cfg);
  if (!session_) {
    std::fprintf(stderr, "[mnn] failed to create encoder session\n");
    return false;
  }

  {
    const auto& inputs = net_->getSessionInputAll(session_);
    for (const auto& kv : inputs) {
      std::vector<int> shape = kv.second->shape();
      for (auto& d : shape) {
        if (d < 0) d = 1;
      }
      net_->resizeTensor(kv.second, shape);
    }
    net_->resizeSession(session_);
  }

  const auto& inputs = net_->getSessionInputAll(session_);
  for (const auto& kv : inputs) {
    const std::string& name = kv.first;
    MNN::Tensor* t = kv.second;
    std::vector<int> shape = t->shape();
    if (name == "x") {
      chunk_size_ = shape.size() >= 2 ? shape[1] : 0;
      feature_dim_ = shape.size() >= 3 ? shape[2] : 0;
      continue;
    }
    StateBuf sb;
    sb.shape = shape;
    sb.is_int = IsIntType(t->getType());
    size_t elems = 1;
    for (int d : shape) elems *= static_cast<size_t>(d);
    sb.data.assign(elems * 4, 0);
    state_in_names_.push_back(name);
    state_out_names_.push_back("new_" + name);
    states_[name] = std::move(sb);
  }

  const auto& outputs = net_->getSessionOutputAll(session_);
  auto it = outputs.find("encoder_out");
  if (it == outputs.end()) {
    std::fprintf(stderr, "[mnn] encoder_out not found\n");
    return false;
  }
  std::vector<int> oshape = it->second->shape();
  out_frames_ = oshape.size() >= 2 ? oshape[1] : 0;
  out_dim_ = oshape.size() >= 3 ? oshape[2] : 0;

  std::fprintf(stderr,
               "[mnn] encoder: chunk=%d feat=%d out_frames=%d out_dim=%d "
               "states=%zu\n",
               chunk_size_, feature_dim_, out_frames_, out_dim_,
               state_in_names_.size());
  Reset();
  return chunk_size_ > 0 && feature_dim_ > 0;
}

void MnnEncoder::Reset() {
  for (auto& kv : states_) {
    std::fill(kv.second.data.begin(), kv.second.data.end(), 0);
  }
}

void MnnEncoder::Run(const float* features, std::vector<float>* encoder_out) {
  MNN::Tensor* x = net_->getSessionInput(session_, "x");
  CopyToDevice(x, features,
               sizeof(float) * static_cast<size_t>(chunk_size_) * feature_dim_);

  for (const auto& name : state_in_names_) {
    MNN::Tensor* t = net_->getSessionInput(session_, name.c_str());
    const StateBuf& sb = states_[name];
    CopyToDevice(t, sb.data.data(), sb.data.size());
  }

  net_->runSession(session_);

  MNN::Tensor* o = net_->getSessionOutput(session_, "encoder_out");
  encoder_out->resize(static_cast<size_t>(out_frames_) * out_dim_);
  CopyFromDevice(o, encoder_out->data(), sizeof(float) * encoder_out->size());

  for (size_t i = 0; i < state_in_names_.size(); ++i) {
    MNN::Tensor* s =
        net_->getSessionOutput(session_, state_out_names_[i].c_str());
    StateBuf& sb = states_[state_in_names_[i]];
    size_t bytes = static_cast<size_t>(s->size());
    sb.data.resize(bytes);
    CopyFromDevice(s, sb.data.data(), bytes);
  }
}

// ------------------------------------------------------------------ Decoder
MnnDecoder::~MnnDecoder() {
  if (net_ && session_) {
    net_->releaseSession(session_);
  }
}

bool MnnDecoder::Init(const std::string& path, int num_threads) {
  net_.reset(MNN::Interpreter::createFromFile(path.c_str()),
             MNN::Interpreter::destroy);
  if (!net_) {
    std::fprintf(stderr, "[mnn] failed to create decoder from %s\n",
                 path.c_str());
    return false;
  }
  MNN::ScheduleConfig cfg = MakeConfig(num_threads);
  session_ = net_->createSession(cfg);
  if (!session_) {
    return false;
  }

  MNN::Tensor* y = net_->getSessionInput(session_, "y");
  if (y != nullptr) {
    context_size_ = y->shape().size() >= 2 ? y->shape()[1] : 2;
  }
  MNN::Tensor* o = net_->getSessionOutput(session_, "decoder_out");
  if (o != nullptr) {
    dim_ = o->shape().back();
  }
  std::fprintf(stderr, "[mnn] decoder: context=%d dim=%d\n", context_size_,
               dim_);
  return dim_ > 0;
}

void MnnDecoder::Run(const int64_t* y, std::vector<float>* decoder_out) {
  MNN::Tensor* in = net_->getSessionInput(session_, "y");
  halide_type_t type = in->getType();
  MNN::Tensor* host = MNN::Tensor::createHostTensorFromDevice(in, false);
  if (type.code == halide_type_int && type.bits == 64) {
    std::memcpy(host->host<int64_t>(), y, sizeof(int64_t) * context_size_);
  } else {
    int32_t* p = host->host<int32_t>();
    for (int32_t i = 0; i < context_size_; ++i) {
      p[i] = static_cast<int32_t>(y[i]);
    }
  }
  in->copyFromHostTensor(host);
  MNN::Tensor::destroy(host);

  net_->runSession(session_);

  MNN::Tensor* o = net_->getSessionOutput(session_, "decoder_out");
  decoder_out->resize(static_cast<size_t>(dim_));
  CopyFromDevice(o, decoder_out->data(), sizeof(float) * decoder_out->size());
}

// ------------------------------------------------------------------- Joiner
MnnJoiner::~MnnJoiner() {
  if (net_ && session_) {
    net_->releaseSession(session_);
  }
}

bool MnnJoiner::Init(const std::string& path, int num_threads) {
  net_.reset(MNN::Interpreter::createFromFile(path.c_str()),
             MNN::Interpreter::destroy);
  if (!net_) {
    std::fprintf(stderr, "[mnn] failed to create joiner from %s\n",
                 path.c_str());
    return false;
  }
  MNN::ScheduleConfig cfg = MakeConfig(num_threads);
  session_ = net_->createSession(cfg);
  if (!session_) {
    return false;
  }
  MNN::Tensor* jo = net_->getSessionOutput(session_, "logit");
  if (jo != nullptr) {
    vocab_size_ = jo->shape().back();
  }
  MNN::Tensor* enc = net_->getSessionInput(session_, "encoder_out");
  if (enc != nullptr) {
    dim_ = enc->shape().back();
  }
  std::fprintf(stderr, "[mnn] joiner: dim=%d vocab=%d\n", dim_, vocab_size_);
  return vocab_size_ > 0 && dim_ > 0;
}

void MnnJoiner::Run(const float* encoder_out, const float* decoder_out,
                    std::vector<float>* logit) {
  MNN::Tensor* enc = net_->getSessionInput(session_, "encoder_out");
  CopyToDevice(enc, encoder_out, sizeof(float) * dim_);
  MNN::Tensor* dec = net_->getSessionInput(session_, "decoder_out");
  CopyToDevice(dec, decoder_out, sizeof(float) * dim_);

  net_->runSession(session_);

  MNN::Tensor* o = net_->getSessionOutput(session_, "logit");
  logit->resize(static_cast<size_t>(vocab_size_));
  CopyFromDevice(o, logit->data(), sizeof(float) * logit->size());
}

}  // namespace kws