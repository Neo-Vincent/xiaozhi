#ifndef KWS_MNN_KWS_H_
#define KWS_MNN_KWS_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "context_graph.h"
#include "feature_extractor.h"
#include "keyword_decoder.h"
#include "mnn_models.h"
#include "symbol_table.h"

namespace kws {

struct KwsConfig {
  int32_t sample_rate = 16000;
  int32_t feature_dim = 80;
  int32_t num_threads = 2;
  int32_t max_active_paths = 4;
  int32_t num_trailing_blanks = 1;
  float keywords_score = 3.0f;
  float keywords_threshold = 0.1f;
};

// End-to-end streaming keyword spotter backed by MNN.
class KeywordSpotter {
 public:
  KeywordSpotter();
  ~KeywordSpotter();

  // `model_dir` must contain encoder/decoder/joiner .mnn and tokens.txt.
  // `keywords` contains one keyword per line, in the sherpa pinyin token
  // format (e.g. "n ǐ h ǎo x iǎo zh ì @你好小智").
  bool Init(const std::string& model_dir, const std::string& keywords,
            const KwsConfig& config = {});

  void AcceptWaveform(const float* waveform, int32_t n);
  void InputFinished();

  // Decode all currently available chunks, appending any detected keywords.
  void Decode(std::vector<KeywordResult>* results);

  // Streaming decode: process every fully-available chunk without padding the
  // tail. Safe to call after every AcceptWaveform() (a no-op when no whole
  // chunk is ready). Appends any detected keywords to `results`.
  void DecodeAvailable(std::vector<KeywordResult>* results);

  // Reset the decoder hypotheses (re-arm the keyword graph). Keeps the
  // feature/encoder streaming state; results may still arrive for audio
  // already fed. Mirrors sherpa's automatic trailing-blank re-arm.
  void Reset();

 private:
  bool IsReady() const;
  void DecodeOneChunk(std::vector<KeywordResult>* results);
  void Flush(std::vector<KeywordResult>* results);

  bool EncodeKeywords(const std::string& keywords,
                      std::vector<std::vector<int32_t>>* token_ids,
                      std::vector<std::string>* phrases,
                      std::vector<float>* scores,
                      std::vector<float>* thresholds);

  KwsConfig config_;
  FeatureExtractor feat_;
  MnnEncoder encoder_;
  MnnDecoder decoder_;
  MnnJoiner joiner_;
  SymbolTable sym_;
  ContextGraphPtr graph_;
  std::unique_ptr<KeywordDecoder> kw_decoder_;

  int32_t num_processed_frames_ = 0;
  int32_t chunk_size_ = 0;
  int32_t chunk_shift_ = 0;
};

}  // namespace kws

#endif  // KWS_MNN_KWS_H_