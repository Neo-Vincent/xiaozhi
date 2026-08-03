#include "media_player_impl.h"

#include <mad.h>

#include <condition_variable>
#include <cstring>

#include "http_stream.h"

namespace xzcli {

namespace {
constexpr size_t kRingCapacity = 48000 * 4;  // ~4 seconds of 48 kHz mono PCM
}  // namespace

MediaPlayer::MediaPlayer(AudioIO* audio) : audio_(audio) {
    ring_cap_ = kRingCapacity;
    ring_.resize(ring_cap_);
    ring_head_ = ring_tail_ = 0;
}

MediaPlayer::~MediaPlayer() {
    Stop();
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

void MediaPlayer::SetVolume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    volume_percent_ = percent;
}

void MediaPlayer::OutputLoop() {
    const size_t frame = 480;  // 10 ms @ 48 kHz
    std::vector<int16_t> pcm(frame);
    auto frame_start = std::chrono::steady_clock::now();
    while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        if (state_ == IMediaPlayer::PlayerState::kPaused) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            frame_start = std::chrono::steady_clock::now();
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
            audio_->Play(pcm.data(), frame);
        }
        // Pace output to real time (10 ms per 480 samples @48kHz) so decode
        // stays in sync even when the audio device is null/headless.
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - frame_start);
        if (elapsed < std::chrono::milliseconds(10)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10) - elapsed);
        }
        frame_start = std::chrono::steady_clock::now();
    }
    // Drain any remaining buffered audio after decode finishes.
    while (!abort_ && RingPop(pcm.data(), frame)) {
        if (audio_ != nullptr) {
            audio_->Play(pcm.data(), frame);
        }
    }
}

void MediaPlayer::DecodeLoop() {
    HttpStream stream;
    if (!stream.Open(current_url_, 10)) {
        state_ = IMediaPlayer::PlayerState::kIdle;
        return;
    }

    // Standard libmad synchronous decoding.
    mad_stream stream_state;
    mad_frame frame;
    mad_synth synth;
    mad_stream_init(&stream_state);
    mad_frame_init(&frame);
    mad_synth_init(&synth);

    constexpr size_t kInputSize = 8192;
    std::vector<uint8_t> inbuf(kInputSize + MAD_BUFFER_GUARD);
    bool eof = false;

    while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        if (stream_state.buffer == nullptr || stream_state.error == MAD_ERROR_BUFLEN) {
            // Need more input.
            if (eof) {
                break;
            }
            int n = stream.Read(inbuf.data(), kInputSize);
            if (n <= 0) {
                eof = true;
                mad_stream_buffer(&stream_state, inbuf.data(), 0);
                continue;
            }
            mad_stream_buffer(&stream_state, inbuf.data(), static_cast<unsigned long>(n));
        }

        if (mad_frame_decode(&frame, &stream_state) == -1) {
            if (MAD_RECOVERABLE(stream_state.error)) {
                continue;
            }
            if (stream_state.error == MAD_ERROR_BUFLEN) {
                continue;
            }
            // Fatal decode error.
            break;
        }

        mad_synth_frame(&synth, &frame);
        for (unsigned i = 0; i < synth.pcm.length; i++) {
            int32_t acc = 0;
            for (unsigned c = 0; c < synth.pcm.channels; c++) {
                acc += synth.pcm.samples[c][i];
            }
            acc /= static_cast<int32_t>(synth.pcm.channels);
            // MAD_F_ONE is 28-bit fixed point -> int16.
            int32_t sample = acc / (MAD_F_ONE / 32768);
            if (sample > 32767) sample = 32767;
            if (sample < -32768) sample = -32768;
            int16_t mono = static_cast<int16_t>(sample);
            int32_t scaled = (static_cast<int32_t>(mono) * volume_percent_) / 100;
            if (scaled > 32767) scaled = 32767;
            if (scaled < -32768) scaled = -32768;
            int16_t v = static_cast<int16_t>(scaled);
            RingPush(&v, 1);
        }
    }

    mad_synth_finish(&synth);
    mad_frame_finish(&frame);
    mad_stream_finish(&stream_state);
    stream.Close();

    if (state_ != IMediaPlayer::PlayerState::kIdle) {
        state_ = IMediaPlayer::PlayerState::kIdle;  // natural end
    }
}

}  // namespace xzcli
