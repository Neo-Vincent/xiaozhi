#ifndef XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H
#define XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"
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

    bool Play(const std::string& url) override;
    void Pause() override;
    void Resume() override;
    void Stop() override;
    IMediaPlayer::PlayerState State() const override { return state_; }
    std::string CurrentUrl() const override { return current_url_; }
    bool Active() const override { return state_ != IMediaPlayer::PlayerState::kIdle; }

private:
    // Decode loop: read from http stream, feed mad, call back for PCM.
    void DecodeLoop();
    // Output loop: drain PCM ring buffer to audio device.
    void OutputLoop();

    // Output sample rate: the device rate when the backend supports it
    // (music plays 44.1k -> 48k directly), else the app rate.
    int OutputRate() const;
    // Push a frame to the device via the device-rate path when available.
    void PlayToDevice(const int16_t* data, size_t samples);

    // Ring buffer helpers.
    void RingPush(const int16_t* data, size_t samples);
    bool RingPop(int16_t* out, size_t samples);

    AudioIO* audio_ = nullptr;
    std::thread decode_thread_;
    std::thread output_thread_;
    std::atomic<IMediaPlayer::PlayerState> state_{IMediaPlayer::PlayerState::kIdle};
    std::string current_url_;

    bool abort_ = false;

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
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H
