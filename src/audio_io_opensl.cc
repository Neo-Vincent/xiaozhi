#include "audio_io_opensl.h"

#include <cstdio>
#include <cstring>

#include "log.h"
#include "uni4mic_capture.h"

namespace xzcli {

namespace {
SLDataFormat_PCM CreatePcmFormat(int sample_rate, int channels) {
    SLDataFormat_PCM format = {};
    format.formatType = SL_DATAFORMAT_PCM;
    format.numChannels = static_cast<SLuint32>(channels);
    format.samplesPerSec = static_cast<SLuint32>(sample_rate * 1000);
    format.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
    format.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
    format.channelMask = channels >= 2 ? (SL_SPEAKER_FRONT_LEFT | SL_SPEAKER_FRONT_RIGHT)
                                       : SL_SPEAKER_FRONT_CENTER;
    format.endianness = SL_BYTEORDER_LITTLEENDIAN;
    return format;
}
}  // namespace

OpenSlAudioIO::OpenSlAudioIO() = default;

OpenSlAudioIO::OpenSlAudioIO(bool use_uni4mic_capture, std::string uni4mic_helper_path)
    : use_uni4mic_(use_uni4mic_capture), uni4mic_helper_path_(std::move(uni4mic_helper_path)) {}

OpenSlAudioIO::~OpenSlAudioIO() {
    Stop();
}

bool OpenSlAudioIO::capture_is_4mic() const { return uni4mic_ != nullptr; }

bool OpenSlAudioIO::capture_connected() const {
    return uni4mic_ != nullptr && uni4mic_->connected();
}

bool OpenSlAudioIO::SendHelperAecRef(const int16_t* data, size_t samples) {
    return uni4mic_ != nullptr && uni4mic_->SendReference(data, samples);
}

bool OpenSlAudioIO::Init(int sample_rate, size_t frame_samples) {
    sample_rate_ = sample_rate;
    frame_samples_ = frame_samples;
    play_rate_ = playback_rate_ > 0 ? playback_rate_ : sample_rate_;
    play_channels_ = 2;  // R1 AK7755 speaker needs stereo

    // TTS (app-rate mono) is resampled to the player rate; music (device rate)
    // is passed through untouched in PlayDeviceRate().
    play_resampler_.Configure(sample_rate_, play_rate_);

    rec_bufs_[0].resize(frame_samples_);
    rec_bufs_[1].resize(frame_samples_);
    play_frame_ = frame_samples_ * play_rate_ / sample_rate_;
    play_bufs_.resize(kNumPlayBufs);
    for (auto& b : play_bufs_) {
        b.resize(play_frame_ * play_channels_);
    }

    if (!InitEngine() || !InitPlayer()) {
        return false;
    }
    if (use_uni4mic_) {
        // Direct R1 4-mic front-end via the root helper's localhost socket. If
        // the helper is not running, fall back to the OpenSL recorder.
        uni4mic_ = std::make_unique<Uni4MicCapture>();
        if (!uni4mic_->Open(sample_rate_, frame_samples_, 12800, uni4mic_helper_path_)) {
            fprintf(stderr, "[opensl] uni4mic helper unreachable; falling back to OpenSL\n");
            uni4mic_.reset();
        }
    }
    if (!uni4mic_) {
        // Recorder is optional: on devices/apps without RECORD_AUDIO the engine
        // still plays (music/volume); only capture/KWS/AEC are unavailable.
        if (InitRecorder()) {
            fprintf(stderr, "[opensl] recorder ready: %d Hz mono\n", sample_rate_);
        } else {
            fprintf(stderr, "[opensl] recorder unavailable; playback only\n");
        }
    }
    return true;
}

bool OpenSlAudioIO::InitEngine() {
    SLresult res = slCreateEngine(&engine_obj_, 0, nullptr, 0, nullptr, nullptr);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] slCreateEngine failed: %u\n", res);
        return false;
    }
    res = (*engine_obj_)->Realize(engine_obj_, SL_BOOLEAN_FALSE);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] Realize engine failed\n");
        return false;
    }
    res = (*engine_obj_)->GetInterface(engine_obj_, SL_IID_ENGINE, &engine_);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] GetInterface engine failed\n");
        return false;
    }
    return true;
}

bool OpenSlAudioIO::InitRecorder() {
    SLDataLocator_IODevice locator = {SL_DATALOCATOR_IODEVICE, SL_IODEVICE_AUDIOINPUT,
                                      SL_DEFAULTDEVICEID_AUDIOINPUT, nullptr};
    SLDataSource source = {&locator, nullptr};

    SLDataLocator_AndroidSimpleBufferQueue sink_loc =
        {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
    SLDataFormat_PCM format = CreatePcmFormat(sample_rate_, 1);
    SLDataSink sink = {&sink_loc, &format};

    const SLInterfaceID ids[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[] = {SL_BOOLEAN_TRUE};
    SLresult res = (*engine_)->CreateAudioRecorder(engine_, &recorder_obj_, &source, &sink, 1,
                                                   ids, req);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] CreateAudioRecorder failed: %u\n", res);
        return false;
    }
    res = (*recorder_obj_)->Realize(recorder_obj_, SL_BOOLEAN_FALSE);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] Realize recorder failed\n");
        return false;
    }
    res = (*recorder_obj_)->GetInterface(recorder_obj_, SL_IID_RECORD, &recorder_);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] GetInterface RECORD failed\n");
        return false;
    }
    res = (*recorder_obj_)->GetInterface(recorder_obj_, SL_IID_ANDROIDSIMPLEBUFFERQUEUE,
                                         &recorder_queue_);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] GetInterface record queue failed\n");
        return false;
    }
    res = (*recorder_queue_)->RegisterCallback(recorder_queue_, &RecorderCallback, this);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] RegisterCallback recorder failed\n");
        return false;
    }
    return true;
}

bool OpenSlAudioIO::InitPlayer() {
    SLDataFormat_PCM format = CreatePcmFormat(play_rate_, play_channels_);
    SLDataLocator_AndroidSimpleBufferQueue locator = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE,
                                                      kNumPlayBufs};
    SLDataSource source = {&locator, &format};

    SLDataLocator_OutputMix output_mix_loc = {SL_DATALOCATOR_OUTPUTMIX, nullptr};
    SLresult res = (*engine_)->CreateOutputMix(engine_, &output_mix_obj_, 0, nullptr, nullptr);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] CreateOutputMix failed\n");
        return false;
    }
    res = (*output_mix_obj_)->Realize(output_mix_obj_, SL_BOOLEAN_FALSE);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] Realize output mix failed\n");
        return false;
    }
    output_mix_loc.outputMix = output_mix_obj_;
    SLDataSink sink = {&output_mix_loc, nullptr};

    const SLInterfaceID ids[] = {SL_IID_ANDROIDSIMPLEBUFFERQUEUE};
    const SLboolean req[] = {SL_BOOLEAN_TRUE};
    res = (*engine_)->CreateAudioPlayer(engine_, &player_obj_, &source, &sink, 1, ids, req);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] CreateAudioPlayer failed: %u\n", res);
        return false;
    }
    res = (*player_obj_)->Realize(player_obj_, SL_BOOLEAN_FALSE);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] Realize player failed\n");
        return false;
    }
    res = (*player_obj_)->GetInterface(player_obj_, SL_IID_PLAY, &player_);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] GetInterface PLAY failed\n");
        return false;
    }
    res = (*player_obj_)->GetInterface(player_obj_, SL_IID_ANDROIDSIMPLEBUFFERQUEUE, &player_queue_);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] GetInterface player queue failed\n");
        return false;
    }
    res = (*player_queue_)->RegisterCallback(player_queue_, &PlayerCallback, this);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] RegisterCallback player failed\n");
        return false;
    }
    fprintf(stderr, "[opensl] player ready: %d Hz, %d ch\n", play_rate_, play_channels_);
    return true;
}

void OpenSlAudioIO::SetCaptureCallback(CaptureCallback cb) {
    capture_cb_ = std::move(cb);
}

void OpenSlAudioIO::RecorderCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx) {
    auto* self = static_cast<OpenSlAudioIO*>(ctx);
    if (self->capture_cb_ && self->running_) {
        self->capture_cb_(self->rec_bufs_[self->rec_idx_].data(), self->frame_samples_);
    }
    self->rec_idx_ ^= 1;
    (*queue)->Enqueue(queue, self->rec_bufs_[self->rec_idx_].data(),
                      static_cast<SLuint32>(self->frame_samples_ * sizeof(int16_t)));
}

// Player callback: the oldest queued buffer finished playing; free it and pump
// the next pending chunk into the device queue. Wake any producer blocked in
// Play()/PlayDeviceRate() so it can enqueue more (device-paced, no drops).
void OpenSlAudioIO::PlayerCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx) {
    (void)queue;
    auto* self = static_cast<OpenSlAudioIO*>(ctx);
    {
        std::lock_guard<std::mutex> lock(self->play_mutex_);
        self->consume_count_++;
        if (!self->queued_idx_.empty()) {
            int idx = self->queued_idx_.front();
            self->queued_idx_.pop_front();
            self->play_buf_in_use_[idx] = false;
        }
        // 5 s device heartbeat: this callback keeps firing while the device is
        // pulling buffers. Silence here = the device stopped consuming.
        if ((self->consume_count_ % 500) == 0) {
            XZ_LOGI("[opensl] device consumed %llu buffers, queued=%zu pending_dev=%zu",
                    (unsigned long long)self->consume_count_, self->queued_idx_.size(),
                    self->play_pending_dev_.size());
        }
    }
    self->PumpPlayback();
    self->play_cv_.notify_all();
}

// Fill the device queue from play_pending_ / play_pending_dev_ as long as free
// buffers exist. Music (play_pending_dev_) is already at the device rate and is
// only widened + volume-scaled; TTS (play_pending_) is resampled to the device
// rate first.
//
// NOTE: PlayerCallback releases play_mutex_ before calling PumpPlayback(), and
// KeepPlaybackAlive() calls PumpPlaybackLocked() while already holding it. This
// assumes the OpenSL Enqueue/Clear/SetPlayState calls below never invoke the
// buffer-queue callback synchronously on the calling thread (the callback runs
// on the AudioTrack thread on Android). If a backend ever did, PlayerCallback
// would re-enter play_mutex_ and self-deadlock.
void OpenSlAudioIO::PumpPlayback() {
    std::lock_guard<std::mutex> lock(play_mutex_);
    PumpPlaybackLocked();
}

// Assumes play_mutex_ is already held by the caller.
void OpenSlAudioIO::PumpPlaybackLocked() {
    if (!running_ || player_queue_ == nullptr) {
        return;
    }
    const bool was_empty = queued_idx_.empty();
    while (!play_pending_dev_.empty() || !play_pending_.empty()) {
        if (queued_idx_.size() >= static_cast<size_t>(kNumPlayBufs)) {
            return;
        }
        int free_idx = -1;
        for (int i = 0; i < kNumPlayBufs; i++) {
            if (!play_buf_in_use_[i]) {
                free_idx = i;
                break;
            }
        }
        if (free_idx < 0) {
            return;
        }
        std::vector<int16_t>& buf = play_bufs_[free_idx];
        size_t take;
        if (!play_pending_dev_.empty()) {
            // Music: already at the device rate, mono.
            take = std::min(play_frame_, play_pending_dev_.size());
            play_chunk_.assign(play_pending_dev_.begin(), play_pending_dev_.begin() + take);
            play_pending_dev_.erase(play_pending_dev_.begin(), play_pending_dev_.begin() + take);
            buf.resize(take * play_channels_);
            const int32_t vol = volume_percent_;
            for (size_t i = 0; i < take; i++) {
                int32_t v = (static_cast<int32_t>(play_chunk_[i]) * vol) / 100;
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                for (int c = 0; c < play_channels_; c++) {
                    buf[i * play_channels_ + c] = static_cast<int16_t>(v);
                }
            }
        } else {
            // TTS: app-rate mono, resample to the device rate.
            take = std::min(frame_samples_, play_pending_.size());
            play_chunk_.assign(play_pending_.begin(), play_pending_.begin() + take);
            play_pending_.erase(play_pending_.begin(), play_pending_.begin() + take);

            play_resampled_.clear();
            play_resampler_.Process(play_chunk_.data(), take, play_resampled_);
            buf.resize(play_resampled_.size() * play_channels_);
            const int32_t vol = volume_percent_;
            for (size_t i = 0; i < play_resampled_.size(); i++) {
                int32_t v = (static_cast<int32_t>(play_resampled_[i]) * vol) / 100;
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                for (int c = 0; c < play_channels_; c++) {
                    buf[i * play_channels_ + c] = static_cast<int16_t>(v);
                }
            }
        }

        play_buf_in_use_[free_idx] = true;
        SLresult res = (*player_queue_)->Enqueue(
            player_queue_, buf.data(),
            static_cast<SLuint32>(buf.size() * sizeof(int16_t)));
        if (res != SL_RESULT_SUCCESS) {
            play_buf_in_use_[free_idx] = false;
            return;
        }
        queued_idx_.push_back(free_idx);
    }
    if (was_empty && !queued_idx_.empty() && player_ != nullptr) {
        // The device buffer queue had fully drained (underrun). The R1's OpenSL
        // player does not reliably resume pulling after the queue empties (e.g.
        // the TTS->music switch), so re-assert PLAYING to kick it back on.
        (*player_)->SetPlayState(player_, SL_PLAYSTATE_PLAYING);
    }
}

bool OpenSlAudioIO::Start() {
    if (player_queue_ == nullptr) {
        return false;
    }
    running_ = true;
    if (uni4mic_) {
        uni4mic_->Start([this](const int16_t* data, size_t samples) {
            if (capture_cb_ && running_) capture_cb_(data, samples);
        });
    } else if (recorder_queue_ != nullptr && recorder_ != nullptr) {
        SLresult res = (*recorder_queue_)->Enqueue(
            recorder_queue_, rec_bufs_[0].data(),
            static_cast<SLuint32>(frame_samples_ * sizeof(int16_t)));
        if (res != SL_RESULT_SUCCESS) {
            fprintf(stderr, "[opensl] initial record enqueue failed\n");
            return false;
        }
        res = (*recorder_queue_)->Enqueue(
            recorder_queue_, rec_bufs_[1].data(),
            static_cast<SLuint32>(frame_samples_ * sizeof(int16_t)));
        if (res != SL_RESULT_SUCCESS) {
            fprintf(stderr, "[opensl] initial record enqueue (2) failed\n");
            return false;
        }
        res = (*recorder_)->SetRecordState(recorder_, SL_RECORDSTATE_RECORDING);
        if (res != SL_RESULT_SUCCESS) {
            fprintf(stderr, "[opensl] SetRecordState failed\n");
            return false;
        }
    }
    SLresult res = (*player_)->SetPlayState(player_, SL_PLAYSTATE_PLAYING);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] SetPlayState failed\n");
        return false;
    }
    return true;
}

// Block until `pending` has room for `samples` (device-paced), then append.
void OpenSlAudioIO::PushPcm(std::deque<int16_t>& pending, size_t max_pending,
                            const int16_t* data, size_t samples) {
    if (!running_ || data == nullptr || samples == 0) {
        return;
    }
    std::unique_lock<std::mutex> lock(play_mutex_);
    const auto t0 = std::chrono::steady_clock::now();
    const auto deadline = t0 + std::chrono::milliseconds(2000);
    while (running_ && pending.size() + samples > max_pending) {
        if (std::chrono::steady_clock::now() >= deadline) {
            // The consumer (OpenSL/HAL) has not drained the buffer in time. Play()
            // runs on the event loop for TTS and on the media output thread for
            // music, so blocking forever here would freeze the device; drop the
            // frame instead (a short audio gap), and let KeepPlaybackAlive reset
            // a stuck device.
            XZ_LOGE("[opensl] PushPcm timed out after 2s (device not draining); "
                    "dropping %zu samples",
                    samples);
            return;
        }
        play_cv_.wait_for(lock, std::chrono::milliseconds(50));
    }
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    if (waited > 500) {
        XZ_LOGW("[opensl] PushPcm waited %lld ms (device not consuming?)",
                (long long)waited);
    }
    pending.insert(pending.end(), data, data + samples);
    lock.unlock();
    PumpPlayback();
}

bool OpenSlAudioIO::Play(const int16_t* data, size_t samples) {
    // TTS path: app-rate (16k) mono; resampled to the device rate in Pump.
    // Keep the buffer small (~6 frames) so the AEC render reference stays
    // closely time-aligned with the actual speaker echo (large buffers add
    // variable delay that AEC3 cannot track).
    PushPcm(play_pending_, frame_samples_ * 6, data, samples);
    return true;
}

bool OpenSlAudioIO::PlayDeviceRate(const int16_t* data, size_t samples) {
    // Music path: already at the device rate (44.1k), passed through as-is.
    PushPcm(play_pending_dev_, play_frame_ * 32, data, samples);
    return true;
}

void OpenSlAudioIO::FlushPlayback() {
    std::lock_guard<std::mutex> lock(play_mutex_);
    play_pending_.clear();
    play_pending_dev_.clear();
    queued_idx_.clear();
    for (int i = 0; i < kNumPlayBufs; i++) {
        play_buf_in_use_[i] = false;
    }
    if (player_queue_ != nullptr) {
        (*player_queue_)->Clear(player_queue_);
    }
    // Wake any producer blocked in PushPcm(): it was waiting for pending space,
    // which we just freed. Without this, a flush during a blocked PushPcm (e.g.
    // a server disconnect while music plays) leaves the output thread blocked
    // forever -> ring fills -> decode stalls.
    play_cv_.notify_all();
}

void OpenSlAudioIO::KeepPlaybackAlive() {
    // The R1's OpenSL player can silently stop pulling queued buffers (it does
    // not always resume after an underrun), which would otherwise deadlock the
    // whole media pipeline (ring fills, decode blocks, no EOF). Detect the
    // stall here - buffers queued but none consumed since the last check - and
    // hard-reset the device queue so playback continues.
    std::lock_guard<std::mutex> lock(play_mutex_);
    if (!running_ || player_ == nullptr) {
        return;
    }
    const uint64_t c = consume_count_;
    if (!queued_idx_.empty() && c == last_consume_count_) {
        // Buffers were queued the whole time and none finished playing: the
        // device is stuck. Drop the stale accounting, clear and re-prime the
        // queue, and force the player back to PLAYING.
        queued_idx_.clear();
        for (int i = 0; i < kNumPlayBufs; i++) {
            play_buf_in_use_[i] = false;
        }
        if (player_queue_ != nullptr) {
            (*player_queue_)->Clear(player_queue_);
        }
        PumpPlaybackLocked();
        (*player_)->SetPlayState(player_, SL_PLAYSTATE_PLAYING);
        XZ_LOGE("[opensl] playback device stalled; reset queue");
    }
    last_consume_count_ = c;
    if (!queued_idx_.empty()) {
        (*player_)->SetPlayState(player_, SL_PLAYSTATE_PLAYING);
    }
}

void OpenSlAudioIO::Stop() {
    running_ = false;
    if (uni4mic_) {
        uni4mic_->Stop();
        uni4mic_.reset();
    }
    if (recorder_ != nullptr) {
        (*recorder_)->SetRecordState(recorder_, SL_RECORDSTATE_STOPPED);
    }
    if (player_ != nullptr) {
        (*player_)->SetPlayState(player_, SL_PLAYSTATE_STOPPED);
    }
    if (recorder_obj_ != nullptr) {
        (*recorder_obj_)->Destroy(recorder_obj_);
        recorder_obj_ = nullptr;
    }
    if (player_obj_ != nullptr) {
        (*player_obj_)->Destroy(player_obj_);
        player_obj_ = nullptr;
    }
    if (output_mix_obj_ != nullptr) {
        (*output_mix_obj_)->Destroy(output_mix_obj_);
        output_mix_obj_ = nullptr;
    }
    if (engine_obj_ != nullptr) {
        (*engine_obj_)->Destroy(engine_obj_);
        engine_obj_ = nullptr;
    }
}

}  // namespace xzcli
