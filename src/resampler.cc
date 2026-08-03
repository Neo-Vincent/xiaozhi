#include "resampler.h"

namespace xzcli {

void Resampler::Configure(int from_rate, int to_rate) {
    from_rate_ = from_rate;
    to_rate_ = to_rate;
    ratio_ = static_cast<float>(to_rate_) / static_cast<float>(from_rate_);
    pos_ = 0.0;
    have_last_ = false;
    pending_out_.clear();
    configured_ = true;
}

void Resampler::Process(const int16_t* in, size_t in_samples, std::vector<int16_t>& out) {
    if (!configured_ || in == nullptr || in_samples == 0) {
        return;
    }
    // pos_ is the input-domain position (in input samples) of the next output
    // sample. Each output sample advances pos_ by 1/ratio_ input samples.
    // We emit output samples while the required input position is within the
    // current chunk.
    double step = 1.0 / ratio_;
    while (pos_ < static_cast<double>(in_samples)) {
        int idx = static_cast<int>(pos_);
        double frac = pos_ - idx;
        int idx2 = idx + 1;
        int16_t s0 = in[idx];
        int16_t s1 = (idx2 < static_cast<int>(in_samples)) ? in[idx2] : in[idx];
        int32_t interp = static_cast<int32_t>(s0) +
                         static_cast<int32_t>((static_cast<int32_t>(s1) - s0) * frac);
        if (interp > 32767) interp = 32767;
        if (interp < -32768) interp = -32768;
        out.push_back(static_cast<int16_t>(interp));
        pos_ += step;
    }
    // Carry the overflow into the next chunk: pos_ is now in [in_samples,
    // in_samples + step). Subtract in_samples so it's relative to the next
    // chunk's start.
    pos_ -= static_cast<double>(in_samples);
    last_in_ = in[in_samples - 1];
    have_last_ = true;
}

void Resampler::Flush(std::vector<int16_t>& out) {
    if (!configured_ || !have_last_) {
        return;
    }
    double step = 1.0 / ratio_;
    while (pos_ < 1.0) {
        out.push_back(last_in_);
        pos_ += step;
    }
    pos_ = 0.0;
    have_last_ = false;
}

}  // namespace xzcli
