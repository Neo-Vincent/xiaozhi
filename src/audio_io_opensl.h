#ifndef XIAOZHI_CLI_AUDIO_IO_OPENSL_H
#define XIAOZHI_CLI_AUDIO_IO_OPENSL_H

#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

#include <SLES/OpenSLES.h>
#include <SLES/OpenSLES_Android.h>

#include "audio_io.h"
#include "resampler.h"

namespace xzcli {

// OpenSL ES audio I/O for Android. This is the "normal" app audio path (the
// audio HAL routes to the mic/speaker), so it needs no root / /dev/snd access
// and works for any standard Android app.
//
// The R1's AK7755 speaker runs at 48 kHz stereo (SetPlaybackRate(48000)), so
// the player is opened at that rate and the 16 kHz app PCM is resampled and
// widened to stereo. Capture is opened at the app rate (16 kHz mono) and the
// HAL does any native-rate conversion.
class OpenSlAudioIO : public AudioIO {
public:
    OpenSlAudioIO();
    ~OpenSlAudioIO() override;

    bool Init(int sample_rate, size_t frame_samples) override;
    void SetCaptureCallback(CaptureCallback cb) override;
    bool Start() override;
    void Stop() override;
    bool Play(const int16_t* data, size_t samples) override;
    void FlushPlayback() override;
    void SetDevices(const std::string&, const std::string&) override {}

    void SetPlaybackRate(int rate) override { playback_rate_ = rate; }
    void SetVolume(int percent) override { volume_percent_ = percent; }
    int Volume() const override { return volume_percent_; }

private:
    bool InitEngine();
    bool InitRecorder();
    bool InitPlayer();
    void PumpPlayback();

    SLObjectItf engine_obj_ = nullptr;
    SLEngineItf engine_ = nullptr;
    SLObjectItf recorder_obj_ = nullptr;
    SLRecordItf recorder_ = nullptr;
    SLAndroidSimpleBufferQueueItf recorder_queue_ = nullptr;
    SLObjectItf player_obj_ = nullptr;
    SLPlayItf player_ = nullptr;
    SLAndroidSimpleBufferQueueItf player_queue_ = nullptr;

    CaptureCallback capture_cb_;
    std::vector<int16_t> rec_bufs_[2];
    int rec_idx_ = 0;
    std::atomic<bool> running_{false};

    // Playback: pending app-rate (16k mono) PCM + buffers handed to OpenSL.
    std::mutex play_mutex_;
    std::deque<int16_t> play_pending_;
    static const int kNumPlayBufs = 4;
    std::vector<int16_t> play_bufs_[kNumPlayBufs];  // device-rate stereo PCM
    std::deque<int> queued_idx_;
    bool play_buf_in_use_[kNumPlayBufs] = {false};

    // Device-rate playback state: 48 kHz stereo on the R1.
    int playback_rate_ = 0;         // 0 = use app rate (from SetPlaybackRate)
    int play_rate_ = 0;             // resolved player hardware rate
    int play_channels_ = 2;         // R1 AK7755 needs stereo
    Resampler play_resampler_;      // app rate -> play rate
    std::vector<int16_t> play_chunk_;      // one frame pulled from pending queue
    std::vector<int16_t> play_resampled_;  // resampled mono at play rate
    std::vector<int16_t> play_stereo_;     // widened + volume-scaled stereo
    int volume_percent_ = 20;

    static void RecorderCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx);
    static void PlayerCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx);
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_OPENSL_H
