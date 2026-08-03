#ifndef XIAOZHI_CLI_RESAMPLER_H
#define XIAOZHI_CLI_RESAMPLER_H

#include <cstdint>
#include <vector>

namespace xzcli {

// Simple streaming linear-interpolation resampler for int16 mono audio.
// Good enough for speech when the rate ratio is small (e.g. 48k->16k).
// For production quality consider a polyphase/sinc resampler.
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
    bool configured_ = false;
    int from_rate_ = 0;
    int to_rate_ = 0;
    float ratio_ = 1.0f;   // to_rate / from_rate
    double pos_ = 0.0;     // read position in input domain (samples)
    int16_t last_in_ = 0;
    bool have_last_ = false;
    std::vector<int16_t> pending_out_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_RESAMPLER_H
