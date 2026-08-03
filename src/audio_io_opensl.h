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

namespace xzcli {

// OpenSL ES audio I/O for Android (ARMv7 / any Android NDK target).
//
// Playback uses a double-buffer scheme: Play() appends PCM to a pending queue;
// the player callback drains it into free OpenSL buffers as the device consumes
// them. This produces continuous audio instead of one-shot playback.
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

private:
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
    std::thread capture_thread_;
    std::atomic<bool> running_{false};

    // Playback: pending PCM + buffers handed to OpenSL.
    std::mutex play_mutex_;
    std::deque<int16_t> play_pending_;
    static const int kNumPlayBufs = 4;
    std::vector<int16_t> play_bufs_[kNumPlayBufs];
    std::deque<int> queued_idx_;            // buffer indices currently in the device queue (FIFO)
    bool play_buf_in_use_[kNumPlayBufs] = {false};

    static void RecorderCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx);
    static void PlayerCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx);
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_OPENSL_H
