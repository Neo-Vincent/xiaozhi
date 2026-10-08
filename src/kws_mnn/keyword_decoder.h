#ifndef KWS_MNN_KEYWORD_DECODER_H_
#define KWS_MNN_KEYWORD_DECODER_H_

#include <cstdint>
#include <string>
#include <vector>

#include "context_graph.h"
#include "hypothesis.h"
#include "mnn_models.h"

namespace kws {

struct KeywordResult {
  std::string keyword;              // display phrase, e.g. "你好小智"
  std::vector<int64_t> tokens;      // matched token ids
  std::vector<int32_t> timestamps;  // output frame index of each token
};

// Streaming KWS decoder. Simplified to batch size 1 (single microphone
// stream) from sherpa-onnx's TransducerKeywordDecoder (Apache-2.0).
class KeywordDecoder {
 public:
  KeywordDecoder(MnnEncoder* encoder, MnnDecoder* decoder, MnnJoiner* joiner,
                 ContextGraphPtr graph, int32_t max_active_paths,
                 int32_t num_trailing_blanks, int32_t unk_id);

  // Reset the running hypotheses (does not reset frame_offset).
  void Reset();

  int32_t ContextSize() const { return context_size_; }
  int32_t NumTrailingBlanks() const { return num_trailing_blanks_; }

  // `encoder_out` has num_frames * encoder->OutDim() floats.
  void Decode(const std::vector<float>& encoder_out, int32_t num_frames,
              std::vector<KeywordResult>* results);

 private:
  MnnEncoder* encoder_;
  MnnDecoder* decoder_;
  MnnJoiner* joiner_;
  ContextGraphPtr graph_;
  int32_t max_active_paths_;
  int32_t num_trailing_blanks_threshold_;
  int32_t unk_id_;
  int32_t context_size_;
  int32_t frame_offset_ = 0;
  int32_t num_trailing_blanks_ = 0;
  Hypotheses hyps_;
};

}  // namespace kws

#endif  // KWS_MNN_KEYWORD_DECODER_H_