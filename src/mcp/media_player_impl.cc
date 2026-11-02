#include "media_player_impl.h"

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

#include <condition_variable>
#include <cstring>

#include "http_stream.h"
#include "led.h"
#include "log.h"
#include "resampler.h"

namespace xzcli {

namespace {
constexpr size_t kRingCapacity = 48000 * 4;  // ~4 seconds of 44.1/48 kHz mono PCM
// If the audio device stops consuming for this long while there is data queued,
// the playback is considered stalled and the track is force-ended (music.finished
// still fires, the state machine does not hang). The ring holds ~4 s, so a
// healthy device never comes close to this.
constexpr int64_t kRingStallMs = 10000;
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

size_t MediaPlayer::RingFill() {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    return (ring_tail_ + ring_cap_ - ring_head_) % ring_cap_;
}

bool MediaPlayer::RingPush(const int16_t* data, size_t samples, int64_t stall_ms) {
    std::unique_lock<std::mutex> lock(ring_mutex_);
    // Apply backpressure: wait until there is room instead of dropping PCM, so
    // decode stays in sync with playback and the ring never overflows. If the
    // consumer (the audio device) stalls, this would block forever; bound the
    // wait so the decode loop can detect the stall and end the track.
    const auto t0 = std::chrono::steady_clock::now();
    auto deadline = t0 + std::chrono::milliseconds(stall_ms);
    size_t available = (ring_tail_ + ring_cap_ - ring_head_) % ring_cap_;
    size_t free_space = ring_cap_ - 1 - available;
    while (free_space < samples && !abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        // A pause intentionally stops the output thread from draining the ring,
        // so a full ring during kPaused is NOT a stall: keep waiting (released
        // by Resume()/Stop()) instead of force-ending the track.
        //
        // The assistant's TTS owning the speaker has the same effect: while it
        // streams, the shared OpenSL queue is full of TTS frames, so the music
        // output thread is throttled and the ring stays full. That is not a
        // stalled device either - treating it as one used to stop a healthy
        // track every time "下一首" raced the reply (observed on the R1).
        //
        // While waiting for either of those legitimate reasons, the stall clock
        // must be re-armed: otherwise a RingPush that waited >stall_ms during a
        // pause/reply trips the moment playback resumes and the track is killed
        // (observed: "music paused" for a long reply -> immediate
        // "playback stalled; stopping track" on tts:stop).
        const bool legit_wait =
            (state_ == IMediaPlayer::PlayerState::kPaused) ||
            (start_gate_ && !start_gate_());
        if (legit_wait) {
            deadline = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(stall_ms);
        } else if (std::chrono::steady_clock::now() >= deadline) {
            return false;
        }
        ring_cv_.wait_for(lock, std::chrono::milliseconds(5));
        available = (ring_tail_ + ring_cap_ - ring_head_) % ring_cap_;
        free_space = ring_cap_ - 1 - available;
    }
    if (abort_ || state_ == IMediaPlayer::PlayerState::kIdle) {
        return false;
    }
    const auto waited = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0)
                            .count();
    if (waited > 500) {
        XZ_LOGW("[music] RingPush waited %lld ms (output not draining); ring full",
                (long long)waited);
    }
    for (size_t i = 0; i < samples; i++) {
        ring_[ring_tail_] = data[i];
        ring_tail_ = (ring_tail_ + 1) % ring_cap_;
    }
    ring_cv_.notify_all();
    return true;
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

void MediaPlayer::SetPlayerState(IMediaPlayer::PlayerState s) {
    if (state_ == s) {
        return;
    }
    state_ = s;
    if (state_observer_) {
        state_observer_(s);
    }
}

// Downsample one output frame (device rate) to 16 kHz and forward it to the
// AEC render reference callback. The reference is fed here - after the ring
// buffer, right before the PCM reaches the audio device - so its echo-path
// delay is dominated by the fixed OpenSL queue + HAL latency (like the TTS
// reference, which is fed right before Play()), NOT the variable 0-4 s ring
// buffer. No-op when no callback is registered (AEC off / headless).
void MediaPlayer::FeedAecReference(const int16_t* data, size_t samples) {
    if (!render_ref_cb_ || data == nullptr || samples == 0) {
        return;
    }
    constexpr int kAecRefRate = 16000;
    const int out_rate = OutputRate();
    if (out_rate == kAecRefRate) {
        render_ref_cb_(data, samples);
        return;
    }
    if (!aec_ref_resampler_.configured() || aec_ref_resample_from_rate_ != out_rate) {
        aec_ref_resampler_.Configure(out_rate, kAecRefRate);
        aec_ref_resample_from_rate_ = out_rate;
    }
    aec_ref_out_.clear();
    aec_ref_resampler_.Process(data, samples, aec_ref_out_);
    if (!aec_ref_out_.empty()) {
        render_ref_cb_(aec_ref_out_.data(), aec_ref_out_.size());
    }
}

bool MediaPlayer::PlayList(const std::vector<std::string>& urls) {
    std::vector<MediaTrack> tracks;
    tracks.reserve(urls.size());
    for (const auto& u : urls) {
        if (!u.empty()) tracks.push_back(MediaTrack{u, std::string(), std::string()});
    }
    return PlayTracks(tracks);
}

bool MediaPlayer::PlayTracks(const std::vector<MediaTrack>& tracks) {
    std::vector<MediaTrack> list;
    list.reserve(tracks.size());
    for (const auto& t : tracks) {
        if (!t.url.empty()) list.push_back(t);
    }
    if (list.empty()) {
        return false;
    }

    Stop();
    played_samples_ = 0;
    {
        // Record the first track before opening (CurrentUrl() must reflect the
        // attempted track even when the open fails immediately).
        std::lock_guard<std::mutex> lock(url_mutex_);
        current_url_ = list.front().url;
        current_title_ = list.front().title;
        current_artist_ = list.front().artist;
        playlist_ = list;
        playlist_pos_ = 0;
    }

    // Open the first playable entry synchronously (bounded by the HTTP
    // timeout) so an immediate failure can be reported to the MCP caller. A
    // broken entry is skipped instead of aborting the whole playlist.
    size_t first = 0;
    while (first < list.size() && !stream_.Open(list[first].url, 10)) {
        if (list.size() > 1) {
            XZ_LOGW("[music] cannot open playlist entry %zu: %s (skipping)", first,
                    list[first].url.c_str());
        }
        first++;
    }
    if (first >= list.size()) {
        abort_ = false;
        std::lock_guard<std::mutex> lock(url_mutex_);
        playlist_.clear();
        playlist_pos_ = -1;
        current_title_.clear();
        current_artist_.clear();
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(url_mutex_);
        current_url_ = list[first].url;
        current_title_ = list[first].title;
        current_artist_ = list[first].artist;
        playlist_pos_ = static_cast<int>(first);
    }
    abort_ = false;
    if (start_gate_ && !start_gate_()) {
        // The assistant is speaking: keep the opened stream ready but silent.
        // The app calls StartDeferred() at tts:stop (or Stop() to discard it),
        // so music never overlaps TTS on the single speaker.
        deferred_.store(true);
        SetPlayerState(IMediaPlayer::PlayerState::kPaused);
        XZ_LOGI("[music] playback deferred until TTS ends: %s", CurrentUrl().c_str());
        return true;
    }
    SetPlayerState(IMediaPlayer::PlayerState::kPlaying);

    decode_thread_ = std::thread(&MediaPlayer::DecodeLoop, this);
    output_thread_ = std::thread(&MediaPlayer::OutputLoop, this);
    return true;
}

bool MediaPlayer::StartDeferred() {
    if (!deferred_.exchange(false)) {
        return false;
    }
    if (state_ != IMediaPlayer::PlayerState::kPaused) {
        // Stopped or otherwise no longer holdable: the request is dropped.
        return false;
    }
    XZ_LOGI("[music] starting deferred playback: %s", CurrentUrl().c_str());
    SetPlayerState(IMediaPlayer::PlayerState::kPlaying);
    decode_thread_ = std::thread(&MediaPlayer::DecodeLoop, this);
    output_thread_ = std::thread(&MediaPlayer::OutputLoop, this);
    return true;
}

bool MediaPlayer::AdvanceToNextTrack() {
    while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        MediaTrack next;
        int index = -1;
        {
            std::lock_guard<std::mutex> lock(url_mutex_);
            if (playlist_pos_ + 1 >= static_cast<int>(playlist_.size())) {
                return false;  // playlist exhausted
            }
            playlist_pos_++;
            index = playlist_pos_;
            next = playlist_[playlist_pos_];
        }
        if (stream_.Open(next.url, 10)) {
            {
                std::lock_guard<std::mutex> lock(url_mutex_);
                current_url_ = next.url;
                current_title_ = next.title;
                current_artist_ = next.artist;
            }
            // Position reporting is per track; the audio ring still holds the
            // tail of the previous track, so the first frames of the new track
            // may become audible slightly after this reset.
            played_samples_ = 0;
            XZ_LOGI("[music] playlist track %d/%d: %s", index + 1, PlaylistSize(),
                    next.url.c_str());
            return true;
        }
        XZ_LOGW("[music] cannot open playlist entry %d: %s (skipping)", index,
                next.url.c_str());
    }
    return false;
}

void MediaPlayer::Pause() {
    if (state_ == IMediaPlayer::PlayerState::kPlaying) {
        SetPlayerState(IMediaPlayer::PlayerState::kPaused);
    }
}

void MediaPlayer::Resume() {
    if (deferred_.load()) {
        // Held for the assistant's TTS: StartDeferred() starts it at tts:stop;
        // flipping the state here would make it play before the reply ends.
        return;
    }
    if (state_ == IMediaPlayer::PlayerState::kPaused) {
        SetPlayerState(IMediaPlayer::PlayerState::kPlaying);
    }
}

void MediaPlayer::Stop() {
    abort_ = true;
    deferred_.store(false);
    // Stop() must not flush the SHARED audio queue while the assistant is
    // speaking: PlayList() calls Stop() first, and a music.play that arrives
    // during TTS would otherwise cut the TTS off mid-sentence. The caller
    // (app) flushes TTS explicitly when it actually aborts a reply.
    const bool tts_active = start_gate_ && !start_gate_();
    SetPlayerState(IMediaPlayer::PlayerState::kIdle);
    // The output thread can be blocked forever in PlayToDevice()'s PushPcm wait
    // when the device stalls: FlushPlayback() empties the pending queues and
    // notifies the waiters, so it exits. The decode thread can be blocked in the
    // stream recv (up to its 10 s SO_RCVTIMEO): Shutdown() aborts that recv
    // immediately, so the joins below are prompt instead of stalling a caller
    // that runs on the event loop (music.stop / music.play / ~MediaPlayer).
    if (audio_ && !tts_active) {
        audio_->FlushPlayback();
    }
    stream_.Shutdown();
    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    if (output_thread_.joinable()) {
        output_thread_.join();
    }
    {
        std::lock_guard<std::mutex> lock(url_mutex_);
        playlist_.clear();
        playlist_pos_ = -1;
        current_title_.clear();
        current_artist_.clear();
    }
    std::lock_guard<std::mutex> lock(ring_mutex_);
    ring_head_ = ring_tail_ = 0;
    abort_ = false;
    played_samples_ = 0;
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
    auto last_beat = std::chrono::steady_clock::now();
    size_t beat_bytes = 0;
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
        // Feed the AEC render reference (16 kHz) for the frame about to be
        // played, so the AEC can cancel the music echo from the mic.
        FeedAecReference(pcm.data(), frame);
        played_samples_ += static_cast<int64_t>(frame);
        // 5 s heartbeat: the output thread is alive and draining the ring.
        beat_bytes += frame;
        const auto now = std::chrono::steady_clock::now();
        if (now - last_beat >= std::chrono::seconds(5)) {
            XZ_LOGI("[music] output beat: ~%d KB, ring fill %zu/%zu", (int)(beat_bytes / 10),
                    (size_t)RingFill(), kRingCapacity);
            beat_bytes = 0;
            last_beat = now;
        }
    }
    // Drain any remaining buffered audio after decode finishes.
    while (!abort_ && RingPop(pcm.data(), frame)) {
        if (audio_ != nullptr) {
            PlayToDevice(pcm.data(), frame);
        }
        FeedAecReference(pcm.data(), frame);
    }
}

void MediaPlayer::DecodeLoop() {
    // The first HTTP stream was already opened synchronously by PlayList().
    mp3dec_frame_info_t info;

    std::vector<uint8_t> inbuf;
    inbuf.reserve(65536);
    uint8_t tmp[8192];
    // minimp3 writes up to MINIMP3_MAX_SAMPLES_PER_FRAME samples per channel.
    std::vector<int16_t> pcm(static_cast<size_t>(MINIMP3_MAX_SAMPLES_PER_FRAME) * 2);
    auto last_beat = std::chrono::steady_clock::now();
    // True when the last playlist entry decoded to a real EOF. On a stall or a
    // network error the track did NOT finish, so music.finished is not sent.
    bool playlist_ended = false;

    while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
        // Each playlist entry gets a fresh decoder state.
        mp3dec_t mp3d;
        mp3dec_init(&mp3d);
        inbuf.clear();
        bool eof = false;
        bool stalled = false;
        bool stream_error = false;
        size_t decoded_frames = 0;

        while (!abort_ && state_ != IMediaPlayer::PlayerState::kIdle) {
            // 5 s heartbeat: the decode thread is making progress.
            const auto now = std::chrono::steady_clock::now();
            if (now - last_beat >= std::chrono::seconds(5)) {
                XZ_LOGI("[music] decode beat: %zu frames, eof=%d", decoded_frames, (int)eof);
                last_beat = now;
            }
            if (!eof && inbuf.size() < 8192) {
                int r = stream_.Read(tmp, sizeof(tmp));
                if (r < 0) {
                    // Network error / read timeout. This is NOT a natural end:
                    // stop the track but do NOT report music.finished (the
                    // server must not switch track or end the session because
                    // the stream hiccupped). r == 0 is the real EOF.
                    stream_error = true;
                    eof = true;
                } else if (r == 0) {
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
            decoded_frames++;

            if (level_observer_) {
                level_observer_(PcmRmsLevel01(mono.data(), mono.size()));
            }

            const int out_rate = OutputRate();
            if (info.hz == out_rate) {
                // Native rate: zero resampling, push straight to the ring buffer.
                for (size_t i = 0; i < mono.size(); i++) {
                    if (!RingPush(&mono[i], 1, kRingStallMs)) {
                        stalled = true;
                        break;
                    }
                }
            } else {
                if (!player_resampler_.configured() || resample_from_rate_ != info.hz) {
                    player_resampler_.Configure(info.hz, out_rate);
                    resample_from_rate_ = info.hz;
                }
                std::vector<int16_t> r;
                player_resampler_.Process(mono.data(), mono.size(), r);
                for (size_t i = 0; i < r.size(); i++) {
                    if (!RingPush(&r[i], 1, kRingStallMs)) {
                        stalled = true;
                        break;
                    }
                }
            }
            if (stalled) {
                XZ_LOGE("[music] playback stalled (device not consuming); stopping track");
                break;
            }
        }

        if (abort_ || state_ == IMediaPlayer::PlayerState::kIdle) {
            break;
        }

        stream_.Close();

        if (stalled) {
            // The track did NOT finish, so music.finished is NOT sent; we just
            // stop so the device state returns to kListening (see the media
            // state observer). The OpenSL keep-alive normally recovers the
            // device before this fires.
            break;
        }
        if (stream_error) {
            XZ_LOGE("[music] stream error; stopping playback (no music.finished)");
            break;
        }

        // Natural EOF of the current entry: continue with the next playlist
        // URL, keeping the player in kPlaying so the device stays in kMusic.
        if (!AdvanceToNextTrack()) {
            playlist_ended = true;
            break;
        }
        XZ_LOGI("[music] next playlist track: %s", CurrentUrl().c_str());
    }

    stream_.Close();

    if (state_ != IMediaPlayer::PlayerState::kIdle) {
        if (playlist_ended && track_ended_cb_) {
            // Whole playlist decoded to EOF: notify the server once.
            track_ended_cb_();
        }
        SetPlayerState(IMediaPlayer::PlayerState::kIdle);
    }
}

}  // namespace xzcli
