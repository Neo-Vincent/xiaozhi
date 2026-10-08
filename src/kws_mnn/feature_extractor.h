#ifndef KWS_MNN_FEATURES_H_
#define KWS_MNN_FEATURES_H_

#include <cstdint>
#include <memory>
#include <vector>

#include "kaldi-native-fbank/csrc/online-feature.h"

namespace kws {

// 80-dim log-mel filterbank features. The options match sherpa-onnx's
// FeatureExtractorConfig defaults, which is what the KWS model was trained
// with (16 kHz, 25 ms window, 10 ms shift, povey window, no dither).
class FeatureExtractor {
 public:
  FeatureExtractor(int32_t sample_rate = 16000, int32_t feature_dim = 80);
  ~FeatureExtractor();

  // `waveform` must be normalized to [-1, 1].
  void AcceptWaveform(const float* waveform, int32_t n);
  void InputFinished();

  int32_t NumFramesReady() const;
  int32_t FeatureDim() const { return feature_dim_; }

  // Return `n` frames starting at `frame_index`, flattened row-major
  // (n * feature_dim).
  std::vector<float> GetFrames(int32_t frame_index, int32_t n);

 private:
  std::unique_ptr<knf::OnlineFbank> fbank_;
  int32_t feature_dim_;
  int32_t last_frame_index_ = 0;
};

}  // namespace kws

#endif  // KWS_MNN_FEATURES_H_