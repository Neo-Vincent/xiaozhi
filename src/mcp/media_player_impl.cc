#include "media_player_impl.h"

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#include <condition_variable>
#include <cstring>

#include "http_stream.h"
#include "resampler.h"

namespace xzcli {

namespace {
constexpr size_t kRingCapacity = 48000 * 4;  // ~4 seconds of 44.1/48 kHz mono PCM
}  // namespace

MediaPlayer::MediaPlayer(AudioIO* audio) : audio_(audio) {
    ring_cap_ = kRingCapacity;
    ring_.resize(ring_cap_);
    ring_head_ = ring_tail_ = 0;
}

MediaPlayer::~MediaPlayer() {
    Stop();
}

int MediaPlayer::OutputRate() const {
    if (audio_ != nullptr && audio_->supports_device_rate() && audio_->device_rate() > 0) {
        return audio_->device_rate();
    }
    if (audio_ != nullptr && audio_->sample_rate() > 0) {
        return audio_->sample_rate();
    }
    return 16000;
}

void MediaPlayer::PlayToDevice(const int16_t* data, size_t samples) {
    if (audio_->supports_device_rate()) {
        audio_->PlayDeviceRate(data, samples);
    } else {
        audio_->Play(data, samples);
    }
}

void MediaPlayer::RingPush(const int16_t* data, size_t samples) {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    // Apply backpressure: wait until there is room instead of dropping PCM,
    // so decode stays in sync with playback and the ring never overflows.
    size_t available = (ring_tail_ + ring_cap_ - ring_head_) % ring_cap_;
    size_t free_space = ring_cap_ - 1 - available;
    while (free_space < samples && !abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        ring_cv_.wait_for(lock, std::chrono::milliseconds(5));
        available = (ring_tail_ + ring_cap_ - ring_head_) % ring_cap_;
        free_space = ring_cap_ - 1 - available;
    }
    if (abort_ || state_ == IMediaPlayer::PlayerState::kIdle) {
        return;
    }
    for (size_t i = 0; i < samples; i++) {
        ring_[ring_tail_] = data[i];
        ring_tail_ = (ring_tail_ + 1) % ring_cap_;
    }
    ring_cv_.notify_all();
}

bool MediaPlayer::RingPop(int16_t* out, size_t samples) {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    size_t available = (ring_tail_ + ring_cap_ - ring_head_) % ring_cap_;
    if (available < samples) {
        return false;
    }
    for (size_t i = 0; i < samples; i++) {
        out[i] = ring_[ring_head_];
        ring_head_ = (ring_head_ + 1) % ring_cap_;
    }
    return true;
}

bool MediaPlayer::Play(const std::string& url) {
    Stop();
    current_url_ = url;
    abort_ = false;
    state_ = IMediaPlayer::PlayerState::kPlaying;

    decode_thread_ = std::thread(&MediaPlayer::DecodeLoop, this);
    output_thread_ = std::thread(&MediaPlayer::OutputLoop, this);
    return true;
}

void MediaPlayer::Pause() {
    if (state_ == IMediaPlayer::PlayerState::kPlaying) {
        state_ = IMediaPlayer::PlayerState::kPaused;
    }
}

void MediaPlayer::Resume() {
    if (state_ == IMediaPlayer::PlayerState::kPaused) {
        state_ = IMediaPlayer::PlayerState::kPlaying;
    }
}

void MediaPlayer::Stop() {
    abort_ = true;
    state_ = IMediaPlayer::PlayerState::kIdle;
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    if (output_thread_.joinable()) {
        output_thread_.join();
    }
    std::lock_guard<std::mutex> lock(ring_mutex_);
    ring_head_ = ring_tail_ = 0;
    abort_ = false;
}

void MediaPlayer::OutputLoop() {
    // Playback pace is driven by the audio device: PlayDeviceRate()/Play()
    // block when the device's queue is full, so this loop simply drains the
    // ring at whatever rate the device consumes. Only when there is no audio
    // device (headless) do we pace with a sleep to keep decode in sync. The
    // ring buffer absorbs decode jitter so the device never starves.
    const int out_rate = OutputRate();
    const size_t frame = static_cast<size_t>(out_rate) / 100;  // 10 ms
    std::vector<int16_t> pcm(frame);
    while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        if (state_ == IMediaPlayer::PlayerState::kPaused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (!RingPop(pcm.data(), frame)) {
            // Ring empty. If the decode loop already ended (state may still be
            // Playing until we observe it below), wait a bit for it to drain.
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
            if (state_ == IMediaPlayer::PlayerState::kIdle) {
                break;
            }
            continue;
        }
        if (audio_ != nullptr) {
            PlayToDevice(pcm.data(), frame);
        } else {
            // Headless: pace to real time so decode stays in sync.
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    // Drain any remaining buffered audio after decode finishes.
    while (!abort_ && RingPop(pcm.data(), frame)) {
        if (audio_ != nullptr) {
            PlayToDevice(pcm.data(), frame);
        }
    }
}

void MediaPlayer::DecodeLoop() {
    HttpStream stream;
    if (!stream.Open(current_url_, 10)) {
        state_ = IMediaPlayer::PlayerState::kIdle;
        return;
    }

    // minimp3 streaming decode. Its output is a clean, ffmpeg-quality MP3
    // decode (no high-frequency noise like libmad's), so no post-filtering is
    // needed; when the MP3 rate matches the output rate we pass PCM straight
    // through with no resampling (44.1 kHz -> the R1's 44.1 kHz OpenSL device).
    mp3dec_t mp3d;
    mp3dec_init(&mp3d);
    mp3dec_frame_info_t info;

    std::vector<uint8_t> inbuf;
    inbuf.reserve(65536);
    uint8_t tmp[8192];
    // minimp3 writes up to MINIMP3_MAX_SAMPLES_PER_FRAME samples per channel.
    std::vector<int16_t> pcm(static_cast<size_t>(MINIMP3_MAX_SAMPLES_PER_FRAME) * 2);
    bool eof = false;

    while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        if (!eof && inbuf.size() < 8192) {
            int r = stream.Read(tmp, sizeof(tmp));
            if (r <= 0) {
                eof = true;
            } else {
                inbuf.insert(inbuf.end(), tmp, tmp + r);
            }
        }
        if (inbuf.empty() && eof) {
            break;
        }

        int n = mp3dec_decode_frame(&mp3d, inbuf.data(), inbuf.size(), pcm.data(), &info);
        if (n <= 0) {
            // No frame decoded yet. Consume any bytes minimp3 skipped while
            // searching for a sync, then either fetch more input or finish.
            size_t consumed = static_cast<size_t>(info.frame_bytes);
            if (consumed > 0 && consumed <= inbuf.size()) {
                inbuf.erase(inbuf.begin(), inbuf.begin() + consumed);
            }
            if (eof) {
                break;
            }
            if (inbuf.size() > 256 * 1024) {
                inbuf.erase(inbuf.begin(), inbuf.begin() + 16384);
            }
            continue;
        }

        size_t consumed = static_cast<size_t>(info.frame_bytes);
        if (consumed > inbuf.size()) consumed = inbuf.size();
        inbuf.erase(inbuf.begin(), inbuf.begin() + consumed);

        if (info.channels < 1 || n < 1) {
            continue;
        }
        // minimp3 returns `n` = samples PER CHANNEL; the pcm buffer is
        // interleaved (n * channels samples). Downmix to mono 16-bit. (Each
        // decoded frame must yield n mono samples, otherwise playback runs
        // too fast - this was the cause of fast-forwarded music.)
        std::vector<int16_t> mono;
        mono.reserve(static_cast<size_t>(n));
        for (int i = 0; i < n; i++) {
            int32_t acc = 0;
            for (int c = 0; c < info.channels; c++) {
                acc += pcm[i * info.channels + c];
            }
            acc /= info.channels;
            if (acc > 32767) acc = 32767;
            if (acc < -32768) acc = -32768;
            mono.push_back(static_cast<int16_t>(acc));
        }
        if (mono.empty()) {
            continue;
        }

        const int out_rate = OutputRate();
        if (info.hz == out_rate) {
            // Native rate: zero resampling, push straight to the ring buffer.
            for (size_t i = 0; i < mono.size(); i++) {
                RingPush(&mono[i], 1);
            }
        } else {
            if (!player_resampler_.configured() || resample_from_rate_ != info.hz) {
                player_resampler_.Configure(info.hz, out_rate);
                resample_from_rate_ = info.hz;
            }
            std::vector<int16_t> r;
            player_resampler_.Process(mono.data(), mono.size(), r);
            for (size_t i = 0; i < r.size(); i++) {
                RingPush(&r[i], 1);
            }
        }
    }

    stream.Close();

    if (state_ != IMediaPlayer::PlayerState::kIdle) {
        state_ = IMediaPlayer::PlayerState::kIdle;  // natural end
    }
}

}  // namespace xzcli
