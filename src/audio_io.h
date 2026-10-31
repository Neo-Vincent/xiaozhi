#ifndef XIAOZHI_CLI_AUDIO_IO_H
#define XIAOZHI_CLI_AUDIO_IO_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>

namespace xzcli {

// Audio I/O backend. Captures mic PCM and plays PCM on the speaker.
//
// The capture callback is invoked from a dedicated audio thread with
// `frame_samples` int16 samples at `sample_rate` Hz, mono. The playback path
// is pull-based: call Play() to enqueue PCM for the output device.
class AudioIO {
public:
    using CaptureCallback = std::function<void(const int16_t* data, size_t samples)>;

    virtual ~AudioIO() = default;

    // Open capture and playback at the given sample rate / frame size.
    // Returns false on failure.
    virtual bool Init(int sample_rate, size_t frame_samples) = 0;

    // Set the capture callback; must be called before Start().
    virtual void SetCaptureCallback(CaptureCallback cb) = 0;

    // Start capture thread and playback device.
    virtual bool Start() = 0;

    // Stop and release.
    virtual void Stop() = 0;

    // Enqueue PCM for playback. Non-blocking; returns false if the buffer is full.
    virtual bool Play(const int16_t* data, size_t samples) = 0;

    // Play PCM that is already at the device playback rate (mono). Backends
    // implement this so callers (e.g. the media player) can feed high-rate
    // audio (MP3 at its native rate) straight to the device, skipping the
    // app-rate resample. This keeps music full-bandwidth instead of crushing
    // it through the 16 kHz app rate. Returns false if unsupported.
    virtual bool PlayDeviceRate(const int16_t* data, size_t samples) {
        (void)data;
        (void)samples;
        return false;
    }

    // True if PlayDeviceRate() is implemented (music can bypass the app rate).
    virtual bool supports_device_rate() const { return false; }

    // True when the capture is already echo-cancelled by the backend front-end
    // (e.g. the ReSpeaker's librespeaker VEP Alango AEC), independent of
    // config_.use_aec (which only controls the WebRTC AEC3). The app uses this
    // to enable full-duplex streaming / barge-in on platforms where the echo is
    // cancelled before the PCM reaches us.
    virtual bool echo_cancelled() const { return false; }

    // R1 4-mic helper AEC: the helper cancels the echo before the beamformer,
    // using the app's playback PCM as the reference. SetHelperAec(true) makes
    // echo_cancelled() true and enables SendHelperAecRef() forwarding.
    virtual void SetHelperAec(bool enabled) { (void)enabled; }
    virtual bool SendHelperAecRef(const int16_t* data, size_t samples) {
        (void)data;
        (void)samples;
        return false;
    }

    // True when capture currently comes from a direct 4-mic front-end rather
    // than the system audio HAL (R1 "uni4mic" backend). Used by the status page.
    virtual bool capture_is_4mic() const { return false; }

    // True when that 4-mic front-end is connected right now (the R1 helper can
    // drop and reconnect at runtime). Meaningless unless capture_is_4mic().
    virtual bool capture_connected() const { return false; }

    // The playback device's hardware sample rate (after Init()).
    virtual int device_rate() const { return sample_rate_; }

    // Clear pending playback audio (e.g. on abort).
    virtual void FlushPlayback() = 0;

    // Re-assert the playback device is running. The R1's OpenSL player can stop
    // pulling queued buffers on its own (underrun recovery quirk); the app calls
    // this periodically while music plays so a stalled track keeps playing.
    // No-op on backends without such a quirk.
    virtual void KeepPlaybackAlive() {}

    // Optionally set explicit capture/playback device names before Init().
    // The OpenSL ES backend ignores these (it uses the system audio HAL).
    virtual void SetDevices(const std::string& capture, const std::string& playback) = 0;

    // Optionally force the playback sample rate (the R1 music player runs at
    // 44.1 kHz so MP3 is played natively). 0 = app rate.
    virtual void SetPlaybackRate(int rate) { (void)rate; }

    // Software playback volume (0-100). Applied to the PCM before it reaches
    // the device. Defaults to 50 (first-boot volume). Used by the web UI volume
    // control on devices without a hardware volume control.
    virtual void SetVolume(int percent) { (void)percent; }
    virtual int Volume() const { return 50; }

    int sample_rate() const { return sample_rate_; }
    size_t frame_samples() const { return frame_samples_; }

protected:
    int sample_rate_ = 0;
    size_t frame_samples_ = 0;
};

// Factory: ALSA on Linux, OpenSL ES on Android. `backend` selects the Android
// capture path: "uni4mic" uses the R1's 4-mic front-end via a root helper (see
// uni4mic_capture.h); anything else uses the system audio HAL via OpenSL ES.
// `uni4mic_helper` is the path to that helper binary (for su auto-start).
// Ignored on non-Android builds.
std::unique_ptr<AudioIO> CreateAudioIO(const std::string& backend = "opensl",
                                       const std::string& uni4mic_helper = "");

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_H
