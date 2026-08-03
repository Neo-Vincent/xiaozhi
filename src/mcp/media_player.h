#ifndef XIAOZHI_CLI_MEDIA_PLAYER_H
#define XIAOZHI_CLI_MEDIA_PLAYER_H

#include <string>

namespace xzcli {

// Media player interface. MCP tools depend only on this interface; the
// concrete implementation is provided by the app (dependency injection).
// This keeps the MCP module decoupled from the audio plumbing.
class IMediaPlayer {
public:
    virtual ~IMediaPlayer() = default;

    enum class PlayerState {
        kIdle,
        kPlaying,
        kPaused,
    };

    // Start streaming + decoding `url`. Returns false on immediate failure.
    virtual bool Play(const std::string& url) = 0;
    virtual void Pause() = 0;
    virtual void Resume() = 0;
    virtual void Stop() = 0;

    // Volume in [0, 100].
    virtual void SetVolume(int percent) = 0;
    virtual int Volume() const = 0;

    virtual PlayerState State() const = 0;
    virtual std::string CurrentUrl() const = 0;

    // True while a track is being fetched/decoded (i.e. not idle).
    virtual bool Active() const = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MEDIA_PLAYER_H
