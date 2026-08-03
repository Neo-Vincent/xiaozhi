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

// libmad-based MP3 streaming player. Plays on the app's audio output device.
// Implements IMediaPlayer. Not thread-safe except through the documented
// public methods (Play/Pause/Resume/Stop/SetVolume are safe to call from any
// thread; state reads are atomic).
class MediaPlayer : public IMediaPlayer {
public:
    // audio is borrowed; must outlive this object.
    explicit MediaPlayer(AudioIO* audio);
    ~MediaPlayer() override;

    bool Play(const std::string& url) override;
    void Pause() override;
    void Resume() override;
    void Stop() override;
    void SetVolume(int percent) override;
    int Volume() const override { return volume_percent_; }
    IMediaPlayer::PlayerState State() const override { return state_; }
    std::string CurrentUrl() const override { return current_url_; }
    bool Active() const override { return state_ != IMediaPlayer::PlayerState::kIdle; }

private:
    // Decode loop: read from http stream, feed mad, call back for PCM.
    void DecodeLoop();
    // Output loop: drain PCM ring buffer to audio device.
    void OutputLoop();

    // Ring buffer helpers.
    void RingPush(const int16_t* data, size_t samples);
    bool RingPop(int16_t* out, size_t samples);

    AudioIO* audio_ = nullptr;
    std::thread decode_thread_;
    std::thread output_thread_;
    std::atomic<IMediaPlayer::PlayerState> state_{IMediaPlayer::PlayerState::kIdle};
    std::atomic<int> volume_percent_{70};
    std::string current_url_;

    bool abort_ = false;

    // PCM ring buffer (16-bit mono, 48 kHz).
    std::mutex ring_mutex_;
    std::condition_variable ring_cv_;
    std::vector<int16_t> ring_;
    size_t ring_head_ = 0;
    size_t ring_tail_ = 0;
    size_t ring_cap_ = 0;

    // Sinc resampler from MP3 native rate to the app output rate.
    Resampler player_resampler_;
    int resample_from_rate_ = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MEDIA_PLAYER_IMPL_H
