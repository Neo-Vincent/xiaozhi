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

    // Clear pending playback audio (e.g. on abort).
    virtual void FlushPlayback() = 0;

    // Optionally set explicit capture/playback device names before Init().
    // ALSA backend uses these directly (e.g. "plughw:1,0" / "plughw:2,0").
    virtual void SetDevices(const std::string& capture, const std::string& playback) = 0;

    // Optionally force the playback hardware sample rate (e.g. the R1 AK7755
    // distorts at 16 kHz; use 48000 and let the backend resample). 0 = app rate.
    virtual void SetPlaybackRate(int rate) { (void)rate; }

    // Software playback volume (0-100). Applied to the PCM before it reaches
    // the device. Defaults to 20 (first-boot volume). Used by the web UI volume
    // control on devices without a hardware volume control.
    virtual void SetVolume(int percent) { (void)percent; }
    virtual int Volume() const { return 20; }

    int sample_rate() const { return sample_rate_; }
    size_t frame_samples() const { return frame_samples_; }

protected:
    int sample_rate_ = 0;
    size_t frame_samples_ = 0;
};

// Factory: ALSA on Linux, OpenSL ES on Android.
std::unique_ptr<AudioIO> CreateAudioIO();

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_H
