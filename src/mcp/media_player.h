#ifndef XIAOZHI_CLI_MEDIA_PLAYER_H
#define XIAOZHI_CLI_MEDIA_PLAYER_H

#include <functional>
#include <string>
#include <vector>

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

    // Observes playback state changes. Invoked from the thread that changed
    // the state (the caller of Play/Pause/Resume/Stop, or the decode thread
    // when a track ends naturally). The app uses it to keep its own device
    // state machine in sync and to enforce TTS/music mutual exclusion.
    using StateObserver = std::function<void(PlayerState)>;
    virtual void SetStateObserver(StateObserver cb) = 0;

    // Called once when the whole playlist ends NATURALLY (the last track was
    // decoded to EOF), not on Stop()/Pause(). A single-URL Play() behaves like
    // a one-item playlist. The app uses it to notify the server
    // (music.finished) so the server can decide what to do next.
    using TrackEndedCallback = std::function<void()>;
    virtual void SetTrackEndedCallback(TrackEndedCallback cb) = 0;

    // Observes the decoded playback level (0.0-1.0 RMS), fed once per decoded
    // frame. The app uses it to drive the LED brightness while music plays.
    // Invoked from the decode thread.
    using LevelObserver = std::function<void(float)>;
    virtual void SetLevelObserver(LevelObserver cb) = 0;

    // Far-end (AEC render reference) PCM, 16 kHz mono int16, fed once per
    // output frame right before the PCM is pushed to the audio device. The app
    // uses it as the AEC3 render reference for music (the TTS reference is fed
    // separately in the protocol path), so the AEC can cancel the music echo
    // from the mic capture. Invoked from the output thread. The samples are the
    // UNSCALED playback PCM (the software volume is applied in the audio
    // backend, matching the TTS reference which the app also stores unscaled).
    using RenderReferenceCallback = std::function<void(const int16_t* data, size_t samples)>;
    virtual void SetRenderReferenceCallback(RenderReferenceCallback cb) = 0;

    // Start streaming + decoding a playlist. The first entry that can be
    // opened is started synchronously (bounded by the HTTP timeout); the
    // remaining entries are fetched and played back-to-back as each track
    // reaches EOF. Entries that cannot be opened are skipped. Returns false
    // only when no entry could be opened.
    virtual bool PlayList(const std::vector<std::string>& urls) = 0;

    // Convenience wrapper for a single track.
    bool Play(const std::string& url) { return PlayList(std::vector<std::string>{url}); }

    virtual void Pause() = 0;
    virtual void Resume() = 0;
    virtual void Stop() = 0;

    virtual PlayerState State() const = 0;
    virtual std::string CurrentUrl() const = 0;

    // 0-based index of the track currently playing, and the number of entries
    // in the current playlist (0 when idle). Single-track playback reports
    // index 0 / size 1.
    virtual int PlaylistIndex() const { return 0; }
    virtual int PlaylistSize() const {
        return State() == PlayerState::kIdle ? 0 : 1;
    }

    // Approximate playback position in ms (0 when idle). A live HTTP MP3 stream
    // has no known total duration, so only the position is reported.
    virtual int PositionMs() const = 0;

    // True while a track is being fetched/decoded (i.e. not idle).
    virtual bool Active() const = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_MEDIA_PLAYER_H
