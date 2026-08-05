#ifndef XIAOZHI_CLI_AEC_CALIB_H
#define XIAOZHI_CLI_AEC_CALIB_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"

namespace xzcli {

// Measures the AEC echo-path delay of an AudioIO backend by playing a periodic
// test burst through the speaker and cross-correlating the raw mic capture
// against it. Different devices have different OpenSL/HAL playback latencies,
// so `aec_render_delay_ms` must be calibrated per device; this is that tool.
//
// While calibrating, the caller must route the raw mic PCM to OnCapture() (no
// AEC / no encode) and suspend normal audio handling.
class AecCalibrator {
public:
    explicit AecCalibrator(AudioIO* audio);
    ~AecCalibrator();

    AecCalibrator(const AecCalibrator&) = delete;
    AecCalibrator& operator=(const AecCalibrator&) = delete;

    // Start a measurement at the given playback volume (0-100). The volume is
    // set on the audio backend by the calibration thread. Returns false if a
    // calibration is already running.
    bool Start(int volume);

    bool calibrating() const { return running_.load(); }
    bool done() const { return done_.load(); }

    // Feed raw mic PCM. Called from the audio capture thread while calibrating.
    void OnCapture(const int16_t* data, size_t samples);

    // Block until the current run finishes (or timeout_ms elapses). Returns the
    // measured echo-path delay in ms (>= 0), or -1 on failure / timeout / no
    // valid echo detected.
    int WaitResult(int timeout_ms);

private:
    void Run(int volume);
    void Compute();

    AudioIO* audio_;
    std::atomic<bool> running_{false};
    std::atomic<bool> done_{false};
    std::atomic<int> result_ms_{-1};
    std::thread thread_;

    std::mutex mutex_;
    std::condition_variable cv_;
    std::vector<int16_t> capture_;  // raw mic, rolling
    std::vector<int16_t> tx_;       // periodic test signal
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AEC_CALIB_H
