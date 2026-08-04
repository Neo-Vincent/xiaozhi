#include "vad.h"

#include <cmath>

namespace xzcli {

void VadDetector::Process(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) {
        return;
    }

    // RMS of the frame.
    double sum_sq = 0.0;
    for (size_t i = 0; i < samples; i++) {
        const double v = static_cast<double>(data[i]);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples));

    // Level meter: map -60..0 dBFS to 0..100%.
    constexpr double kFullScale = 32768.0;
    const double db = 20.0 * std::log10((rms + 1e-9) / kFullScale);
    double pct = (db + 60.0) * (100.0 / 60.0);
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    level_.store(static_cast<int>(pct + 0.5));

    // Speech hysteresis: become "speaking" above -42 dBFS and only drop back
    // to silence after a few consecutive quiet (< -48 dBFS) frames.
    constexpr double kSpeechDb = -42.0;
    constexpr double kSilenceDb = -48.0;
    constexpr int kHangoverFrames = 3;
    if (db >= kSpeechDb) {
        speaking_.store(true);
        silent_frames_ = 0;
    } else if (db < kSilenceDb) {
        if (silent_frames_ < kHangoverFrames) {
            silent_frames_++;
        }
        if (silent_frames_ >= kHangoverFrames) {
            speaking_.store(false);
        }
    }
}

}  // namespace xzcli
