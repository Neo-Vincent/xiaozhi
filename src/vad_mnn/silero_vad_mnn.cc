#include "vad_mnn/silero_vad_mnn.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include <MNN/expr/ExprCreator.hpp>
#include <MNN/expr/Module.hpp>

namespace xzcli {

namespace {
// 2 LSTM layers x batch 1 x 64 hidden units (flattened).
constexpr int kLstmStateSize = 2 * 1 * 64;
}  // namespace

MnnSileroVad::MnnSileroVad() {
    h_.assign(kLstmStateSize, 0.0f);
    c_.assign(kLstmStateSize, 0.0f);
}

MnnSileroVad::~MnnSileroVad() = default;

bool MnnSileroVad::Init(const std::string& model_path, int sample_rate,
                        int num_threads, float threshold) {
    if (sample_rate != 16000) {
        std::fprintf(stderr,
                     "[vad_mnn] Silero v4 model requires 16 kHz, got %d Hz\n",
                     sample_rate);
    }
    sample_rate_ = sample_rate;
    threshold_ = threshold;

    static const std::vector<std::string> kInputs = {"input", "sr", "h", "c"};
    static const std::vector<std::string> kOutputs = {"output", "hn", "cn"};

    MNN::ScheduleConfig schedule;
    schedule.type = MNN_FORWARD_CPU;
    schedule.numThread = num_threads > 0 ? num_threads : 1;
    MNN::BackendConfig backend;
    backend.memory = MNN::BackendConfig::Memory_Low;
    schedule.backendConfig = &backend;
    runtime_.reset(
        MNN::Express::Executor::RuntimeManager::createRuntimeManager(schedule));

    MNN::Express::Module::Config config;
    config.dynamic = false;
    config.shapeMutable = true;
    config.rearrange = false;

    module_.reset(MNN::Express::Module::load(kInputs, kOutputs,
                                             model_path.c_str(), runtime_,
                                             &config));
    if (!module_) {
        std::fprintf(stderr, "[vad_mnn] failed to load Silero VAD model: %s\n",
                     model_path.c_str());
        return false;
    }

    // Sherpa-onnx defaults used by VadDetector::Init (see src/vad.cc).
    min_speech_samples_ = static_cast<int32_t>(sample_rate_ * 0.1f);
    min_silence_samples_ = static_cast<int32_t>(sample_rate_ * 0.24f);

    ready_ = true;
    Reset();
    std::fprintf(stderr, "[vad_mnn] Silero VAD (MNN) ready: %s\n",
                 model_path.c_str());
    return true;
}

void MnnSileroVad::Reset() {
    if (!ready_) return;
    ResetStates();
    start_ = -1;
}

void MnnSileroVad::ResetStates() {
    std::fill(h_.begin(), h_.end(), 0.0f);
    std::fill(c_.begin(), c_.end(), 0.0f);
    triggered_ = false;
    current_sample_ = 0;
    temp_start_ = 0;
    temp_end_ = 0;
}

float MnnSileroVad::RunModel(const float* samples, int32_t n) {
    using MNN::Express::VARP;

    const MNN::Express::INTS x_shape = {1, n};
    VARP x = MNN::Express::_Const(samples, x_shape, MNN::Express::NCHW,
                                  halide_type_of<float>());
    const MNN::Express::INTS sr_shape = {1};
    VARP sr = MNN::Express::_Const(&sample_rate_, sr_shape, MNN::Express::NCHW,
                                   halide_type_of<int>());
    const MNN::Express::INTS state_shape = {2, 1, 64};
    VARP h = MNN::Express::_Const(h_.data(), state_shape, MNN::Express::NCHW,
                                  halide_type_of<float>());
    VARP c = MNN::Express::_Const(c_.data(), state_shape, MNN::Express::NCHW,
                                  halide_type_of<float>());

    std::vector<VARP> outputs =
        module_->onForward({std::move(x), std::move(sr), std::move(h),
                            std::move(c)});
    if (outputs.size() < 3) {
        return 0.0f;
    }

    const float prob = outputs[0]->readMap<float>()[0];
    const float* new_h = outputs[1]->readMap<float>();
    const float* new_c = outputs[2]->readMap<float>();
    std::memcpy(h_.data(), new_h, kLstmStateSize * sizeof(float));
    std::memcpy(c_.data(), new_c, kLstmStateSize * sizeof(float));
    return prob;
}

bool MnnSileroVad::IsSpeechWindow(const float* samples, int32_t n) {
    const float prob = RunModel(samples, n);
    const float threshold = threshold_;

    current_sample_ += window_size_;

    if (prob > threshold && temp_end_ != 0) {
        temp_end_ = 0;
    }

    if (prob > threshold && temp_start_ == 0) {
        // Speech onset: wait until min_speech_duration is satisfied.
        temp_start_ = current_sample_;
        return false;
    }

    if (prob > threshold && temp_start_ != 0 && !triggered_) {
        if (current_sample_ - temp_start_ < min_speech_samples_) {
            return false;
        }
        triggered_ = true;
        return true;
    }

    if (prob < threshold && !triggered_) {
        temp_start_ = 0;
        temp_end_ = 0;
        return false;
    }

    const float neg_threshold = std::max(threshold - 0.15f, 0.01f);
    if (prob > neg_threshold && triggered_) {
        return true;
    }

    if (prob < threshold && triggered_) {
        if (temp_end_ == 0) {
            temp_end_ = current_sample_;
        }
        if (current_sample_ - temp_end_ < min_silence_samples_) {
            return true;  // brief pause inside the utterance
        }
        temp_start_ = 0;
        temp_end_ = 0;
        triggered_ = false;
        return false;
    }

    return false;
}

bool MnnSileroVad::AcceptWaveform(const float* samples, int32_t n) {
    if (!ready_ || samples == nullptr || n <= 0) {
        return speech();
    }

    last_.insert(last_.end(), samples, samples + n);
    if (static_cast<int32_t>(last_.size()) < window_size_) {
        return speech();
    }

    // Window shift == window size for the v4 model.
    const int32_t k =
        (static_cast<int32_t>(last_.size()) - window_size_) / window_size_ + 1;
    const float* p = last_.data();
    bool is_speech = false;
    for (int32_t i = 0; i < k; ++i, p += window_size_) {
        is_speech = IsSpeechWindow(p, window_size_) || is_speech;
    }
    last_.erase(last_.begin(),
                last_.begin() + static_cast<size_t>(k) * window_size_);

    start_ = is_speech ? 1 : -1;
    return start_ != -1;
}

}  // namespace xzcli
