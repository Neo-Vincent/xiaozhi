#ifndef XIAOZHI_CLI_AUDIO_IO_ALSA_H
#define XIAOZHI_CLI_AUDIO_IO_ALSA_H

#include <alsa/asoundlib.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "resampler.h"

namespace xzcli {

// ALSA-based audio I/O for desktop Linux / Android devices with direct ALSA
// access (e.g. Phicomm R1). Supports hardware at a different sample rate than
// the application by resampling in software.
class AlsaAudioIO : public AudioIO {
public:
    AlsaAudioIO();
    ~AlsaAudioIO() override;

    bool Init(int sample_rate, size_t frame_samples) override;
    void SetCaptureCallback(CaptureCallback cb) override;
    bool Start() override;
    void Stop() override;
    bool Play(const int16_t* data, size_t samples) override;
    void FlushPlayback() override;
    void SetDevices(const std::string& capture, const std::string& playback) override {
        capture_device_ = capture;
        playback_device_ = playback;
    }

private:
    void CaptureLoop();

    snd_pcm_t* capture_ = nullptr;
    snd_pcm_t* playback_ = nullptr;
    CaptureCallback capture_cb_;
    std::thread capture_thread_;
    std::atomic<bool> running_{false};
    std::mutex play_mutex_;
    std::vector<int16_t> play_buffer_;
    std::vector<int16_t> capture_buf_;
    std::vector<int16_t> resample_buf_;

    // Hardware capture/playback rate (may differ from app sample_rate_).
    int capture_hw_rate_ = 0;
    int playback_hw_rate_ = 0;
    std::string capture_device_;
    std::string playback_device_;
    Resampler capture_resampler_;
    Resampler playback_resampler_;
    std::vector<int16_t> playback_resample_buf_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_ALSA_H
