#ifndef XIAOZHI_CLI_AEC_H
#define XIAOZHI_CLI_AEC_H

#include <cstddef>
#include <cstdint>
#include <vector>

namespace xzcli {

// WebRTC AudioProcessing wrapper. By default runs full AEC3 (acoustic echo
// cancellation) plus noise suppression / high-pass / transient suppression on
// the capture stream. Pass enable_aec=false to run ONLY the noise-suppression
// chain (no echo canceller): a device with a poor-SNR far-field mic (e.g. the
// R1) can then clean the near-end signal before upload without the AEC3
// over-suppression risk. In that mode no render reference is needed.
//
// Use:
//   Aec aec;
//   aec.Init(16000, 60);               // 16 kHz, 60 ms frames, AEC3 on
//   aec.Init(16000, 60, false);        // same, but noise-suppression only
//   // For each block of mic capture:
//   aec.ProcessCapture(mic_pcm, samples);   // echo-suppressed / denoised
//   // Only when AEC3 is enabled, for each block of speaker playback:
//   aec.ProcessRender(speaker_pcm, samples);   // reference (far-end) signal
class Aec {
public:
    Aec();
    ~Aec();

    Aec(const Aec&) = delete;
    Aec& operator=(const Aec&) = delete;

    // Initialize APM at given sample rate (Hz) and frame duration (ms). With
    // enable_aec=true the full AEC3 echo canceller runs (callers must feed the
    // speaker reference via ProcessRender); with false only the noise-suppression
    // chain (HPF + NS + transient suppression) runs, which needs no reference.
    // Returns false on failure.
    bool Init(int sample_rate, int frame_duration_ms, bool enable_aec = true);

    // Feed the far-end (speaker) reference signal. data length in samples.
    void ProcessRender(const int16_t* data, size_t samples);

    // Process capture (mic) signal in place; removes echo and returns true if
    // an output frame is ready.
    void ProcessCapture(int16_t* data, size_t samples);

    // Reset the internal APM state (delay estimation, adaptive filter, NS
    // buffers) while keeping the configuration. Call when the render reference
    // is dropped (e.g. TTS ended): without it the echo canceller keeps the
    // old far-end path and suppresses near-end speech that follows.
    void Reset();

    bool initialized() const { return initialized_; }
    int frame_samples() const { return frame_samples_; }
    // True when the full AEC3 echo canceller is active (vs noise-suppression
    // only). When false, do not feed the render reference.
    bool echo_cancellation_enabled() const { return aec_enabled_; }

    // Access the underlying webrtc::AudioProcessing (test tools only).
    void* RawApm() const { return apm_; }

private:
    void* apm_ = nullptr;  // webrtc::AudioProcessing*
    bool initialized_ = false;
    bool aec_enabled_ = false;
    int sample_rate_ = 0;
    int frame_duration_ms_ = 0;
    int frame_samples_ = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AEC_H
