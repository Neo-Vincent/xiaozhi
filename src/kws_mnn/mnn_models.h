#ifndef KWS_MNN_MNN_MODELS_H_
#define KWS_MNN_MNN_MODELS_H_

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace MNN {
class Interpreter;
class Session;
}  // namespace MNN

namespace kws {

// A per-state buffer kept on the host. Both float and int32 states use 4
// bytes per element, so no separate handling is needed for storage.
struct StateBuf {
  std::vector<int> shape;
  bool is_int = false;
  std::vector<char> data;
};

// Streaming zipformer2 encoder exported to MNN.
//   x: (1, chunk_size, feat_dim) float
//   38 states: cached_key/val/conv/nonlin + embed_states + processed_lens
//   output: encoder_out + 38 new states
class MnnEncoder {
 public:
  ~MnnEncoder();
  bool Init(const std::string& path, int num_threads = 2);
  void Reset();

  int32_t ChunkSize() const { return chunk_size_; }
  int32_t FeatureDim() const { return feature_dim_; }
  int32_t OutFrames() const { return out_frames_; }
  int32_t OutDim() const { return out_dim_; }

  void Run(const float* features, std::vector<float>* encoder_out);

 private:
  std::shared_ptr<MNN::Interpreter> net_;
  MNN::Session* session_ = nullptr;

  std::vector<std::string> state_in_names_;   // includes "processed_lens"
  std::vector<std::string> state_out_names_;  // "new_" + state_in_names_
  std::map<std::string, StateBuf> states_;

  int32_t chunk_size_ = 0;
  int32_t feature_dim_ = 0;
  int32_t out_frames_ = 0;
  int32_t out_dim_ = 0;
};

// Prediction (decoder) network: y (1, context_size) -> decoder_out (1, dim)
class MnnDecoder {
 public:
  ~MnnDecoder();
  bool Init(const std::string& path, int num_threads = 2);

  int32_t ContextSize() const { return context_size_; }
  int32_t Dim() const { return dim_; }

  void Run(const int64_t* y, std::vector<float>* decoder_out);

 private:
  std::shared_ptr<MNN::Interpreter> net_;
  MNN::Session* session_ = nullptr;
  int32_t context_size_ = 2;
  int32_t dim_ = 0;
};

// Joiner: encoder_out (1, dim) + decoder_out (1, dim) -> logit (1, vocab)
class MnnJoiner {
 public:
  ~MnnJoiner();
  bool Init(const std::string& path, int num_threads = 2);

  int32_t Dim() const { return dim_; }
  int32_t VocabSize() const { return vocab_size_; }

  void Run(const float* encoder_out, const float* decoder_out,
           std::vector<float>* logit);

 private:
  std::shared_ptr<MNN::Interpreter> net_;
  MNN::Session* session_ = nullptr;
  int32_t dim_ = 0;
  int32_t vocab_size_ = 0;
};

}  // namespace kws

#endif  // KWS_MNN_MNN_MODELS_H_