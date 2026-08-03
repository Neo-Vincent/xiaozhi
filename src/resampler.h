#ifndef XIAOZHI_CLI_RESAMPLER_H
#define XIAOZHI_CLI_RESAMPLER_H

#include <cstdint>
#include <vector>

namespace xzcli {

// Streaming windowed-sinc (band-limited) resampler for int16 mono audio.
// Handles arbitrary from_rate -> to_rate including streaming across Process()
// calls via a small input history buffer. Used for 16k TTS -> 48k playback
// (R1 AK7755 runs at 48 kHz) and for MP3 (44.1/48k) -> app rate.
class Resampler {
public:
    Resampler() = default;

    // from_rate/to_rate in Hz. Call once before processing.
    void Configure(int from_rate, int to_rate);

    // Feed input samples; appends resampled output to `out`.
    void Process(const int16_t* in, size_t in_samples, std::vector<int16_t>& out);

    // Number of resampled samples pending in internal buffer (in target rate).
    size_t PendingSamples() const { return pending_out_.size(); }

    void Flush(std::vector<int16_t>& out);

    bool configured() const { return configured_; }
    float ratio() const { return ratio_; }

private:
    // Filter tap count (each side). A windowed sinc with this many taps keeps
    // music intelligible; larger costs more CPU on the ARMv7 R1.
    static const int kTaps = 48;
    static const int kHalf = kTaps / 2;

    bool configured_ = false;
    int from_rate_ = 0;
    int to_rate_ = 0;
    float ratio_ = 1.0f;   // to_rate / from_rate
    double pos_ = 0.0;     // next output's position in input-sample domain
    double step_ = 1.0;    // input samples per output sample (1/ratio)
    double cutoff_ = 0.0;  // normalized low-pass cutoff (fraction of input rate)
    // The last kHalf input samples of the previous chunk (for the filter taps
    // that reach before the current chunk).
    std::vector<int16_t> history_;
    std::vector<int16_t> pending_out_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_RESAMPLER_H
