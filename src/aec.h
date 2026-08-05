#ifndef XIAOZHI_CLI_AEC_H
#define XIAOZHI_CLI_AEC_H

#include <cstdint>
#include <vector>

namespace xzcli {

// WebRTC AEC3 (acoustic echo cancellation) wrapper.
//
// Use:
//   Aec aec;
//   aec.Init(16000, 10);       // 16 kHz, 10 ms frames
//   // For each 10ms of speaker playback:
//   aec.ProcessRender(speaker_pcm, samples);   // reference (far-end) signal
//   // For each 10ms of mic capture:
//   aec.ProcessCapture(mic_pcm, samples);      // returns echo-suppressed signal
//
// Render and capture frames are processed in blocks of `frame_samples` samples
// (10 ms). Callers must buffer appropriately.
class Aec {
public:
    Aec();
    ~Aec();

    Aec(const Aec&) = delete;
    Aec& operator=(const Aec&) = delete;

    // Initialize APM with AEC3 at given sample rate (Hz) and frame duration (ms).
    // Returns false on failure.
    bool Init(int sample_rate, int frame_duration_ms);

    // Feed the far-end (speaker) reference signal. data length in samples.
    void ProcessRender(const int16_t* data, size_t samples);

    // Process capture (mic) signal in place; removes echo and returns true if
    // an output frame is ready.
    void ProcessCapture(int16_t* data, size_t samples);

    bool initialized() const { return initialized_; }
    int frame_samples() const { return frame_samples_; }

    // Access the underlying webrtc::AudioProcessing (test tools only).
    void* RawApm() const { return apm_; }

private:
    void* apm_ = nullptr;  // webrtc::AudioProcessing*
    bool initialized_ = false;
    int sample_rate_ = 0;
    int frame_duration_ms_ = 0;
    int frame_samples_ = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AEC_H
