#include "audio_io_opensl.h"

#include <cstdio>
#include <cstring>

namespace xzcli {

namespace {
SLDataFormat_PCM CreatePcmFormat(int sample_rate) {
    SLDataFormat_PCM format = {};
    format.formatType = SL_DATAFORMAT_PCM;
    format.numChannels = 1;
    format.samplesPerSec = static_cast<SLuint32>(sample_rate * 1000);
    format.bitsPerSample = SL_PCMSAMPLEFORMAT_FIXED_16;
    format.containerSize = SL_PCMSAMPLEFORMAT_FIXED_16;
    format.channelMask = SL_SPEAKER_FRONT_CENTER;
    format.endianness = SL_BYTEORDER_LITTLEENDIAN;
    return format;
}
}  // namespace

OpenSlAudioIO::OpenSlAudioIO() = default;

OpenSlAudioIO::~OpenSlAudioIO() {
    Stop();
}

bool OpenSlAudioIO::Init(int sample_rate, size_t frame_samples) {
    sample_rate_ = sample_rate;
    frame_samples_ = frame_samples;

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

    rec_bufs_[0].resize(frame_samples_ * 2);
    rec_bufs_[1].resize(frame_samples_ * 2);
    for (int i = 0; i < kNumPlayBufs; i++) {
        play_bufs_[i].resize(frame_samples_);
    }
    if (!InitRecorder()) {
        return false;
    }
    if (!InitPlayer()) {
        return false;
    }
    return true;
}

bool OpenSlAudioIO::InitRecorder() {
    SLDataLocator_IODevice locator = {SL_DATALOCATOR_IODEVICE, SL_IODEVICE_AUDIOINPUT,
                                      SL_DEFAULTDEVICEID_AUDIOINPUT, nullptr};
    SLDataSource source = {&locator, nullptr};

    SLDataFormat_PCM format = CreatePcmFormat(sample_rate_);
    SLDataSink sink = {nullptr, &format};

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
    SLDataFormat_PCM format = CreatePcmFormat(sample_rate_);
    SLDataLocator_AndroidSimpleBufferQueue locator = {SL_DATALOCATOR_ANDROIDSIMPLEBUFFERQUEUE, 2};
    SLDataSource source = {&locator, &format};

    SLDataLocator_OutputMix output_mix_loc = {SL_DATALOCATOR_OUTPUTMIX, nullptr};
    SLObjectItf output_mix_obj = nullptr;
    SLresult res = (*engine_)->CreateOutputMix(engine_, &output_mix_obj, 0, nullptr, nullptr);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] CreateOutputMix failed\n");
        return false;
    }
    res = (*output_mix_obj)->Realize(output_mix_obj, SL_BOOLEAN_FALSE);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] Realize output mix failed\n");
        return false;
    }
    output_mix_loc.outputMix = output_mix_obj;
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
// the next pending chunk into the device queue.
void OpenSlAudioIO::PlayerCallback(SLAndroidSimpleBufferQueueItf queue, void* ctx) {
    (void)queue;
    auto* self = static_cast<OpenSlAudioIO*>(ctx);
    {
        std::lock_guard<std::mutex> lock(self->play_mutex_);
        if (!self->queued_idx_.empty()) {
            int idx = self->queued_idx_.front();
            self->queued_idx_.pop_front();
            self->play_buf_in_use_[idx] = false;
        }
    }
    self->PumpPlayback();
}

// Fill the device queue from play_pending_ as long as free buffers exist.
void OpenSlAudioIO::PumpPlayback() {
    std::lock_guard<std::mutex> lock(play_mutex_);
    if (!running_ || player_queue_ == nullptr) {
        return;
    }
    while (!play_pending_.empty()) {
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
        buf.clear();
        size_t take = std::min(frame_samples_, play_pending_.size());
        buf.insert(buf.end(), play_pending_.begin(), play_pending_.begin() + take);
        play_pending_.erase(play_pending_.begin(), play_pending_.begin() + take);
        play_buf_in_use_[free_idx] = true;
        SLresult res = (*player_queue_)->Enqueue(
            player_queue_, buf.data(), static_cast<SLuint32>(take * sizeof(int16_t)));
        if (res != SL_RESULT_SUCCESS) {
            play_buf_in_use_[free_idx] = false;
            return;
        }
        queued_idx_.push_back(free_idx);
    }
}

bool OpenSlAudioIO::Start() {
    if (capture_cb_ == nullptr || recorder_queue_ == nullptr || player_queue_ == nullptr) {
        return false;
    }
    SLresult res = (*recorder_queue_)->Enqueue(recorder_queue_, rec_bufs_[0].data(),
                                               static_cast<SLuint32>(frame_samples_ * sizeof(int16_t)));
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] initial record enqueue failed\n");
        return false;
    }
    res = (*recorder_queue_)->Enqueue(recorder_queue_, rec_bufs_[1].data(),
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
    res = (*player_)->SetPlayState(player_, SL_PLAYSTATE_PLAYING);
    if (res != SL_RESULT_SUCCESS) {
        fprintf(stderr, "[opensl] SetPlayState failed\n");
        return false;
    }
    running_ = true;
    return true;
}

bool OpenSlAudioIO::Play(const int16_t* data, size_t samples) {
    if (!running_ || data == nullptr || samples == 0) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(play_mutex_);
        play_pending_.insert(play_pending_.end(), data, data + samples);
        // Cap pending to avoid unbounded growth (keep last ~1s).
        const size_t max_pending = frame_samples_ * 32;
        if (play_pending_.size() > max_pending) {
            play_pending_.erase(play_pending_.begin(),
                                play_pending_.begin() + (play_pending_.size() - max_pending));
        }
    }
    PumpPlayback();
    return true;
}

void OpenSlAudioIO::FlushPlayback() {
    std::lock_guard<std::mutex> lock(play_mutex_);
    play_pending_.clear();
    queued_idx_.clear();
    for (int i = 0; i < kNumPlayBufs; i++) {
        play_buf_in_use_[i] = false;
    }
    if (player_queue_ != nullptr) {
        (*player_queue_)->Clear(player_queue_);
    }
}

void OpenSlAudioIO::Stop() {
    running_ = false;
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
    if (engine_obj_ != nullptr) {
        (*engine_obj_)->Destroy(engine_obj_);
        engine_obj_ = nullptr;
    }
}

}  // namespace xzcli
