#ifndef XIAOZHI_CLI_AUDIO_IO_OPENSL_H
#define XIAOZHI_CLI_AUDIO_IO_OPENSL_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include "audio_io.h"
#include "resampler.h"

namespace xzcli {

// Optional direct capture from the R1's RK_MA4 4-mic array (see uni4mic_capture.h).
class Uni4MicCapture;

// OpenSL ES audio I/O for Android. This is the "normal" app audio path (the
// audio HAL routes to the mic/speaker), so it needs no root / /dev/snd access
// and works for any standard Android app.
//
// A SINGLE OpenSL ES player runs at the device rate (44.1 kHz on the R1):
//   - Play()            TTS/opus at the app rate (16k) -> resampled to 44.1k
//   - PlayDeviceRate()  music already at 44.1k          -> passed through
// Music keeps full bandwidth with zero resample; only the 16k TTS is resampled
// (the R1 cannot run two OpenSL players at different rates at once - the
// second player distorts the first, so we cannot play 16k TTS natively).
//
// Both paths block (play_cv_) when the device queue is full so the device
// clock paces the producers and nothing is dropped or skipped.
class OpenSlAudioIO : public AudioIO {
public:
    OpenSlAudioIO();
    OpenSlAudioIO(bool use_uni4mic_capture, std::string uni4mic_helper_path);
    ~OpenSlAudioIO() override;

    bool Init(int sample_rate, size_t frame_samples) override;
    void SetCaptureCallback(CaptureCallback cb) override;
    bool Start() override;
    void Stop() override;
    bool Play(const int16_t* data, size_t samples) override;
    bool PlayDeviceRate(const int16_t* data, size_t samples) override;
    bool supports_device_rate() const override { return true; }
    int device_rate() const override { return play_rate_ > 0 ? play_rate_ : sample_rate_; }
    bool capture_is_4mic() const override;
    bool capture_connected() const override;
    bool echo_cancelled() const override { return helper_aec_; }
    void SetHelperAec(bool enabled) override { helper_aec_ = enabled; }
    bool SendHelperAecRef(const int16_t* data, size_t samples) override;
    void FlushPlayback() override;
    void KeepPlaybackAlive() override;
    void SetDevices(const std::string&, const std::string&) override {}

    void SetPlaybackRate(int rate) override { playback_rate_ = rate; }
    void SetVolume(int percent) override { volume_percent_ = percent; }
    int Volume() const override { return volume_percent_; }

private:
    bool InitEngine();
    bool InitRecorder();
    bool InitPlayer();
    // Fill the device queue. PumpPlayback() takes play_mutex_; the *Locked
    // variant is for callers that already hold it (KeepPlaybackAlive), so the
    // non-recursive mutex is never locked twice on the same thread.
    void PumpPlayback();
    void PumpPlaybackLocked();
    void PushPcm(std::deque<int16_t>& pending, size_t max_pending,
                 const int16_t* data, size_t samples);

    static void RecorderCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx);
    static void PlayerCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx);

    static const int kNumPlayBufs = 4;
    SLObjectItf engine_obj_ = nullptr;
    SLEngineItf engine_ = nullptr;
    SLObjectItf output_mix_obj_ = nullptr;
    SLObjectItf player_obj_ = nullptr;
    SLPlayItf player_ = nullptr;
    SLAndroidSimpleBufferQueueItf player_queue_ = nullptr;
    SLObjectItf recorder_obj_ = nullptr;
    SLRecordItf recorder_ = nullptr;
    SLAndroidSimpleBufferQueueItf recorder_queue_ = nullptr;

    CaptureCallback capture_cb_;
    std::vector<int16_t> rec_bufs_[2];
    int rec_idx_ = 0;
    std::atomic<bool> running_{false};

    // When true, capture comes from the R1's direct card1 + 4-mic front-end
    // (uni4mic_) instead of the OpenSL recorder; playback is unchanged.
    bool use_uni4mic_ = false;
    std::unique_ptr<Uni4MicCapture> uni4mic_;
    std::string uni4mic_helper_path_;
    // In-helper AEC (helper env UNI4MIC_SW_AEC=1): capture is echo-cancelled
    // before the beamformer; forward the app's playback PCM as the reference.
    bool helper_aec_ = false;

    // Playback: pending mono PCM + buffers handed to OpenSL. play_pending_dev_
    // holds music PCM already at the device rate; play_pending_ holds app-rate
    // TTS that is resampled to the device rate in PumpPlayback().
    std::mutex play_mutex_;
    std::condition_variable play_cv_;
    std::deque<int16_t> play_pending_;
    std::deque<int16_t> play_pending_dev_;
    std::vector<std::vector<int16_t>> play_bufs_;
    std::deque<int> queued_idx_;
    bool play_buf_in_use_[kNumPlayBufs] = {false};
    // Number of device buffers consumed since start (incremented in the player
    // callback). Used by KeepPlaybackAlive() to detect a stalled device: if
    // buffers are queued but this does not advance, the R1 player stopped
    // pulling and needs a hard reset.
    uint64_t consume_count_ = 0;
    uint64_t last_consume_count_ = 0;

    int playback_rate_ = 0;  // 0 = use app rate (from SetPlaybackRate)
    int play_rate_ = 0;      // resolved player hardware rate
    size_t play_frame_ = 0;  // one app frame worth of device-rate samples
    int play_channels_ = 2;  // R1 AK7755 needs stereo
    Resampler play_resampler_;      // app rate -> play rate (TTS)
    std::vector<int16_t> play_chunk_;      // temp: one frame pulled from pending
    std::vector<int16_t> play_resampled_;  // resampled mono at play rate
    int volume_percent_ = 50;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_OPENSL_H
