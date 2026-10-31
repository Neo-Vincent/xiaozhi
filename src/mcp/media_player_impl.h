#ifndef XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H
#define XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "http_stream.h"
#include "media_player.h"
#include "resampler.h"

struct mad_decoder;

namespace xzcli {

// minimp3-based MP3 streaming player. Plays on the app's audio output device.
// Implements IMediaPlayer. Not thread-safe except through the documented
// public methods (Play/Pause/Resume/Stop are safe to call from any
// thread; state reads are atomic). Playback volume is applied uniformly by the
// AudioIO output device (see volume.* MCP tools), not by the player.
class MediaPlayer : public IMediaPlayer {
public:
    // audio is borrowed; must outlive this object.
    explicit MediaPlayer(AudioIO* audio);
    ~MediaPlayer() override;

    bool PlayList(const std::vector<std::string>& urls) override;
    bool PlayTracks(const std::vector<MediaTrack>& tracks) override;
    void Pause() override;
    void Resume() override;
    void Stop() override;
    IMediaPlayer::PlayerState State() const override { return state_; }
    std::string CurrentUrl() const override {
        std::lock_guard<std::mutex> lock(url_mutex_);
        return current_url_;
    }
    std::string CurrentTitle() const override {
        std::lock_guard<std::mutex> lock(url_mutex_);
        return current_title_;
    }
    std::string CurrentArtist() const override {
        std::lock_guard<std::mutex> lock(url_mutex_);
        return current_artist_;
    }
    int PlaylistIndex() const override {
        std::lock_guard<std::mutex> lock(url_mutex_);
        return playlist_pos_ < 0 ? 0 : playlist_pos_;
    }
    int PlaylistSize() const override {
        std::lock_guard<std::mutex> lock(url_mutex_);
        return static_cast<int>(playlist_.size());
    }
    bool Active() const override { return state_ != IMediaPlayer::PlayerState::kIdle; }
    int PositionMs() const override {
        const int rate = OutputRate();
        if (rate <= 0) return 0;
        return static_cast<int>(played_samples_.load() * 1000 / rate);
    }
    void SetStateObserver(IMediaPlayer::StateObserver cb) override {
        state_observer_ = std::move(cb);
    }
    void SetTrackEndedCallback(IMediaPlayer::TrackEndedCallback cb) override {
        track_ended_cb_ = std::move(cb);
    }
    void SetLevelObserver(IMediaPlayer::LevelObserver cb) override {
        level_observer_ = std::move(cb);
    }
    void SetRenderReferenceCallback(IMediaPlayer::RenderReferenceCallback cb) override {
        render_ref_cb_ = std::move(cb);
    }
    void SetStartGate(std::function<bool()> gate) override {
        start_gate_ = std::move(gate);
    }
    bool HasDeferredPlay() const override { return deferred_.load(); }
    bool StartDeferred() override;

private:
    // Set the playback state, notifying the observer on change.
    void SetPlayerState(IMediaPlayer::PlayerState s);
    // Downsample one output frame to 16 kHz and forward it to the AEC render
    // reference callback (see the interface doc).
    void FeedAecReference(const int16_t* data, size_t samples);
    // Decode loop: read from http stream, feed mad, call back for PCM. When the
    // current track ends naturally it advances to the next playlist entry
    // without leaving kPlaying, so playback continues seamlessly.
    void DecodeLoop();
    // Open the next playlist entry (skipping unopenable ones). Returns false
    // when the playlist is exhausted (or playback was aborted).
    bool AdvanceToNextTrack();
    // Output loop: drain PCM ring buffer to audio device.
    void OutputLoop();

    // Output sample rate: the device rate when the backend supports it
    // (music plays 44.1k -> 48k directly), else the app rate.
    int OutputRate() const;
    // Push a frame to the device via the device-rate path when available.
    void PlayToDevice(const int16_t* data, size_t samples);

    // Ring buffer helpers. RingPush returns false if the push could not be made
    // within `stall_ms` (the consumer/device is stalled) - used as a backstop
    // so a stalled track is detected as "ended" instead of hanging forever.
    bool RingPush(const int16_t* data, size_t samples, int64_t stall_ms);
    bool RingPop(int16_t* out, size_t samples);
    // Number of samples currently in the ring (diagnostics).
    size_t RingFill();

    AudioIO* audio_ = nullptr;
    std::thread decode_thread_;
    std::thread output_thread_;
    std::atomic<IMediaPlayer::PlayerState> state_{IMediaPlayer::PlayerState::kIdle};
    // current_url_/current_title_/current_artist_ are written by PlayTracks()
    // (event loop / MCP worker) and by the decode thread when it advances to
    // the next entry; they are read by the status page thread, so they are
    // guarded rather than copied unsynchronized. playlist_ holds the current
    // playlist (first entry included); playlist_pos_ indexes the track being
    // played.
    mutable std::mutex url_mutex_;
    std::string current_url_;
    std::string current_title_;
    std::string current_artist_;
    std::vector<MediaTrack> playlist_;
    int playlist_pos_ = -1;
    IMediaPlayer::StateObserver state_observer_;
    IMediaPlayer::TrackEndedCallback track_ended_cb_;
    IMediaPlayer::LevelObserver level_observer_;
    IMediaPlayer::RenderReferenceCallback render_ref_cb_;
    // Set once from the app before playback; read by PlayList() (MCP worker).
    std::function<bool()> start_gate_;
    // A playlist opened by PlayList() but held by start_gate_; StartDeferred()
    // launches the decode/output threads, Stop() discards it.
    std::atomic<bool> deferred_{false};

    // Written by Stop() (event loop / MCP worker / destructor) and read by the
    // decode + output threads: must be atomic (see the class contract above).
    std::atomic<bool> abort_{false};

    // Samples handed to the audio device since Play() (output thread only
    // writes; PositionMs reads). Drives music position reporting.
    std::atomic<int64_t> played_samples_{0};

    // The HTTP stream, opened synchronously by Play() (so immediate failures
    // can be reported to the MCP caller) and consumed by DecodeLoop.
    HttpStream stream_;

    // PCM ring buffer (16-bit mono, 48 kHz).
    std::mutex ring_mutex_;
    std::condition_variable ring_cv_;
    std::vector<int16_t> ring_;
    size_t ring_head_ = 0;
    size_t ring_tail_ = 0;
    size_t ring_cap_ = 0;

    // Sinc resampler used when the MP3 native rate differs from the output
    // rate (e.g. a 48 kHz file on the R1's 44.1 kHz OpenSL device).
    Resampler player_resampler_;
    int resample_from_rate_ = 0;

    // Resampler + scratch for the AEC render reference (output rate -> 16 kHz).
    Resampler aec_ref_resampler_;
    int aec_ref_resample_from_rate_ = 0;
    std::vector<int16_t> aec_ref_out_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H
