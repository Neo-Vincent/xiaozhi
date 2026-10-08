#include "feature_extractor.h"

#include <cstring>

#include "kaldi-native-fbank/csrc/online-feature.h"

namespace kws {

FeatureExtractor::FeatureExtractor(int32_t sample_rate, int32_t feature_dim)
    : feature_dim_(feature_dim) {
  knf::FbankOptions opts;
  opts.frame_opts.samp_freq = static_cast<float>(sample_rate);
  opts.frame_opts.dither = 0.0f;
  opts.frame_opts.snip_edges = false;
  opts.frame_opts.frame_shift_ms = 10.0f;
  opts.frame_opts.frame_length_ms = 25.0f;
  opts.frame_opts.remove_dc_offset = true;
  opts.frame_opts.preemph_coeff = 0.97f;
  opts.frame_opts.window_type = "povey";
  opts.frame_opts.round_to_power_of_two = true;

  opts.mel_opts.num_bins = feature_dim;
  opts.mel_opts.low_freq = 20.0f;
  opts.mel_opts.high_freq = -400.0f;
  opts.mel_opts.is_librosa = false;

  fbank_ = std::make_unique<knf::OnlineFbank>(opts);
}

FeatureExtractor::~FeatureExtractor() = default;

void FeatureExtractor::AcceptWaveform(const float* waveform, int32_t n) {
  // `waveform` is already in [-1, 1] (normalize_samples == true).
  fbank_->AcceptWaveform(16000, waveform, n);
}

void FeatureExtractor::InputFinished() { fbank_->InputFinished(); }

int32_t FeatureExtractor::NumFramesReady() const {
  return fbank_->NumFramesReady();
}

std::vector<float> FeatureExtractor::GetFrames(int32_t frame_index, int32_t n) {
  int32_t discard_num = frame_index - last_frame_index_;
  if (discard_num > 0) {
    fbank_->Pop(discard_num);
  }
  last_frame_index_ = frame_index;

  std::vector<float> ans(static_cast<size_t>(feature_dim_) * n);
  float* p = ans.data();
  for (int32_t i = 0; i != n; ++i) {
    const float* f = fbank_->GetFrame(frame_index + i);
    std::memcpy(p, f, sizeof(float) * feature_dim_);
    p += feature_dim_;
  }
  return ans;
}

}  // namespace kws