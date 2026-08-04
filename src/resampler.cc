#include "resampler.h"

#include <cmath>
#include <cstring>

namespace xzcli {

namespace {
constexpr double kPi = 3.14159265358979323846;

// Windowed-sinc filter tap weight for distance t (in input samples).
// fc is the normalized low-pass cutoff (fraction of input rate).
// A Hann window is applied over +/-half taps.
double TapWeight(double t, double fc, int half) {
    if (t == 0.0) {
        return 2.0 * fc;
    }
    double s = std::sin(2.0 * kPi * fc * t) / (kPi * t);
    // Hann window over [-half, +half].
    double w = 0.5 * (1.0 + std::cos(kPi * t / half));
    return s * w;
}
}  // namespace

void Resampler::Configure(int from_rate, int to_rate) {
    from_rate_ = from_rate;
    to_rate_ = to_rate;
    // step_ = from/to as a double (not via a float intermediate: float would
    // introduce a small but audible pitch/tempo error over long streams).
    ratio_ = static_cast<float>(to_rate_) / static_cast<float>(from_rate_);
    step_ = static_cast<double>(from_rate_) / static_cast<double>(to_rate_);
    // Anti-aliasing cutoff at the lower of the two Nyquist limits, with a small
    // margin to avoid ringing.
    double fc = 0.9 * (to_rate_ < from_rate_ ? static_cast<double>(to_rate_)
                                             : static_cast<double>(from_rate_)) /
                2.0 / static_cast<double>(from_rate_);
    if (fc > 0.45) fc = 0.45;
    cutoff_ = fc;
    pos_ = 0.0;
    history_.clear();
    pending_out_.clear();
    configured_ = true;
}

void Resampler::Process(const int16_t* in, size_t in_samples, std::vector<int16_t>& out) {
    if (!configured_ || in == nullptr || in_samples == 0) {
        return;
    }
    // First call: pre-roll the history with the first sample so the leading
    // filter taps don't see an empty window (avoids a startup transient).
    if (history_.empty()) {
        history_.assign(static_cast<size_t>(kHistory), in[0]);
    }
    // Access an input sample by absolute index; indices below 0 are served from
    // the history buffer. Positive indices are in-bounds only up to the end of
    // this chunk: outputs that would need taps past the chunk are deferred to
    // the next Process() call (never clamped), so every emitted sample is a
    // proper band-limited interpolation.
    auto sample_at = [&](long idx) -> int16_t {
        if (idx < 0) {
            long h = static_cast<long>(history_.size()) + idx;
            if (h >= 0 && h < static_cast<long>(history_.size())) {
                return history_[static_cast<size_t>(h)];
            }
            return history_.front();
        }
        return in[idx];
    };

    const double fc = cutoff_;
    // Emit only while the rightmost tap (center + kHalf) stays within this
    // chunk. The tail whose taps would run past the end is held for the next
    // Process() call; clamping it to the last sample would place a step at
    // every chunk boundary and smear broadband noise across the output
    // (very audible on the 16k->48k upsample used for R1 playback).
    const long max_center = static_cast<long>(in_samples) - kHalf - 1;
    while (pos_ < static_cast<double>(in_samples) &&
           static_cast<long>(pos_) <= max_center) {
        long center = static_cast<long>(pos_);
        double acc = 0.0;
        double wsum = 0.0;
        for (int k = 0; k < kTaps; k++) {
            long idx = center - kHalf + 1 + k;
            double t = pos_ - static_cast<double>(idx);
            double w = TapWeight(t, fc, kHalf);
            wsum += w;
            acc += w * static_cast<double>(sample_at(idx));
        }
        if (wsum != 0.0) {
            acc /= wsum;
        }
        int32_t v = static_cast<int32_t>(std::lround(acc));
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        out.push_back(static_cast<int16_t>(v));
        pos_ += step_;
    }
    pos_ -= static_cast<double>(in_samples);

    // Retain the trailing input samples as history for the next chunk.
    size_t keep = in_samples < static_cast<size_t>(kHistory)
                      ? in_samples
                      : static_cast<size_t>(kHistory);
    if (keep == 0) {
        return;
    }
    history_.assign(in + (in_samples - keep), in + in_samples);
}

void Resampler::Flush(std::vector<int16_t>& out) {
    if (!configured_ || from_rate_ == 0) {
        return;
    }
    // Emit the remaining samples by holding the last input value steady.
    const double fc = cutoff_;
    const int16_t last = history_.empty() ? 0 : history_.back();
    while (pos_ < 1.0) {
        long center = static_cast<long>(pos_);
        double acc = 0.0;
        double wsum = 0.0;
        for (int k = 0; k < kTaps; k++) {
            long idx = center - kHalf + 1 + k;
            double t = pos_ - static_cast<double>(idx);
            double w = TapWeight(t, fc, kHalf);
            wsum += w;
            acc += w * static_cast<double>(last);
        }
        if (wsum != 0.0) {
            acc /= wsum;
        }
        out.push_back(static_cast<int16_t>(std::lround(acc)));
        pos_ += step_;
    }
    pos_ = 0.0;
    history_.clear();
}

}  // namespace xzcli
