#ifndef XIAOZHI_CLI_PROMPT_H
#define XIAOZHI_CLI_PROMPT_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <vector>

#include "audio_io.h"

namespace xzcli {

// Plays short device-side audio prompts ("在的", "网络正在连接") on the app
// audio path when the device wakes outside a continuous conversation. One-shot:
// loads a 16 kHz mono 16-bit WAV, streams it to the output device (device-paced
// through AudioIO::Play, which blocks while its buffer is full), forwards the
// PCM to the AEC render reference so the prompt echo is cancelled from the mic,
// then reports completion. Missing files / no audio device are skipped
// gracefully - the done callback still fires, so the caller always proceeds.
class PromptPlayer {
public:
    // Invoked (on the prompt thread) when the prompt finished playing or was
    // skipped/cancelled. `slot` is the string passed to Play() so the caller
    // can tell which prompt finished. The app posts a kPromptDone event from
    // here (never touches the state machine directly).
    using DoneCallback = std::function<void(const std::string& slot)>;
    // Forwards one chunk of prompt PCM to the AEC render reference (the app's
    // delayed render queue, drained from the capture thread). Called on the
    // prompt thread.
    using AecRenderCallback = std::function<void(const int16_t* data, size_t samples)>;

    // audio is borrowed and must outlive this object (may be null = headless).
    explicit PromptPlayer(AudioIO* audio);
    ~PromptPlayer();

    void SetDoneCallback(DoneCallback cb);
    void SetAecRenderCallback(AecRenderCallback cb);

    // Start playing `file` (16k mono 16-bit WAV). `slot` is echoed back in the
    // done callback. Returns true when a prompt thread was started (the done
    // callback fires later); false when there is no audio device or the file
    // cannot be used - in that case the caller should proceed as if the prompt
    // already finished.
    bool Play(const std::string& file, const std::string& slot);

    // True while a prompt is playing.
    bool Playing() const;

    // Abort an in-flight prompt; the done callback still fires with its slot.
    // Non-blocking for the caller (a short chunk may still be pushed).
    void Cancel();

private:
    void Run(const std::string& file, const std::string& slot);
    bool LoadWav(const std::string& path, std::vector<int16_t>& pcm, int& rate);

    AudioIO* audio_;
    DoneCallback done_cb_;
    AecRenderCallback aec_cb_;
    std::atomic<bool> cancel_{false};
    std::atomic<bool> playing_{false};
    std::thread thread_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_PROMPT_H
