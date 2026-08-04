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
    void SetPlaybackRate(int rate) override { playback_pref_rate_ = rate; }
    void SetVolume(int percent) override {
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        volume_percent_ = percent;
    }
    int Volume() const override { return volume_percent_; }

private:
    void CaptureLoop();

    snd_pcm_t* capture_ = nullptr;
    snd_pcm_t* playback_ = nullptr;
    CaptureCallback capture_cb_;
    std::thread capture_thread_;
    std::atomic<bool> running_{false};
    std::mutex play_mutex_;
    std::vector<int16_t> play_buffer_;
    // Raw capture buffer (byte size depends on negotiated format), plus the
    // downmixed mono 16-bit output of the capture loop.
    std::vector<uint8_t> capture_raw_;
    std::vector<int16_t> capture_mono_;
    std::vector<int16_t> resample_buf_;

    // Hardware capture format/channels (may differ from the 16-bit mono the
    // app consumes). The R1 ES7243 4-mic array is S32_LE stereo @ 48 kHz; the
    // data is left-justified so the top 16 bits carry the audio.
    snd_pcm_format_t capture_format_ = SND_PCM_FORMAT_S16_LE;
    int capture_channels_ = 1;

    // Hardware capture/playback rate (may differ from app sample_rate_).
    int capture_hw_rate_ = 0;
    int playback_hw_rate_ = 0;
    int playback_pref_rate_ = 0;  // forced playback rate (0 = app rate)
    int playback_channels_ = 1;   // negotiated playback channels (R1: 2)
    int codec_card_ = -1;         // R1 AK7755 mixer card, or -1 if not R1
    int volume_percent_ = 20;    // software playback volume (default 20%)
    std::string capture_device_;
    std::string playback_device_;
    std::vector<int16_t> playback_volume_buf_;
    Resampler capture_resampler_;
    Resampler playback_resampler_;
    std::vector<int16_t> playback_resample_buf_;
    std::vector<int16_t> playback_stereo_buf_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_ALSA_H
