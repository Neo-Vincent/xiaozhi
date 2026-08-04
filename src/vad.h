#ifndef XIAOZHI_CLI_VAD_H
#define XIAOZHI_CLI_VAD_H

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace xzcli {

// Lightweight energy-based voice activity detector (local VAD).
//
// Process() should be called once per capture frame with the raw mono int16
// mic PCM. It computes the RMS level of the frame, maps it to a 0-100 input
// level, and updates a smoothed "speaking" state using a hysteresis threshold
// with a short hangover so short pauses don't flap the indicator. Results are
// read thread-safely (atomics) so the web status page can poll them live.
class VadDetector {
public:
    // Feed one mono int16 frame. `samples` is the number of int16 samples.
    void Process(const int16_t* data, size_t samples);

    // True if the mic input is currently detected as speech.
    bool speaking() const { return speaking_.load(); }

    // Current input level in percent (0-100), derived from RMS.
    int level() const { return level_.load(); }

private:
    std::atomic<bool> speaking_{false};
    std::atomic<int> level_{0};
    int silent_frames_ = 0;  // only touched from the capture thread
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VAD_H
