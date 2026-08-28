#ifndef XIAOZHI_CLI_VAD_H
#define XIAOZHI_CLI_VAD_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#if defined(XZ_BUILD_WAKE_WORD) && XZ_BUILD_WAKE_WORD
// Opaque sherpa-onnx voice activity detector (forward decl; see vad.cc). The
// real type is a global C typedef, so this must stay outside any namespace.
struct SherpaOnnxVoiceActivityDetector;
#endif

namespace xzcli {

// Voice activity detector with an energy pre-gate in front of a neural VAD.
//
// The "speaking" decision comes from a sherpa-onnx Silero VAD (a neural VAD,
// comparable to the ESP32's ESP-SR VADN model) so noise is not mistaken for
// speech. To keep idle CPU low on the R1 we run a nearly-free RMS pre-gate
// first: in true silence (RMS below the gate) the neural inference is skipped
// entirely, and audio is only fed to the Silero VAD once there is energy. A
// short hangover keeps "speaking" true across brief pauses. When no neural
// model is configured the detector falls back to the legacy energy hysteresis.
class VadDetector {
public:
    // Initialize the neural VAD from a Silero VAD model path (silero_vad.onnx).
    // Returns false (and keeps energy-only fallback) if the model cannot load
    // or sherpa-onnx support was not compiled in. `pre_gate_db` is the RMS
    // (dBFS) energy gate below which the neural inference is skipped entirely;
    // `silero_threshold` is the Silero speech-detection threshold (0..1).
    bool Init(const std::string& model_path, int sample_rate, int frame_duration_ms,
              double pre_gate_db = -50.0, float silero_threshold = 0.25f);

    // Feed one mono int16 frame. `samples` is the number of int16 samples.
    void Process(const int16_t* data, size_t samples);

    // Update only the RMS level meter, skipping the speech decision (and the
    // neural inference). Used in states where the VAD decision is not needed
    // (listening: the mic goes straight to the server, which does its own
    // VAD/ASR) but the web level meter should stay live.
    void UpdateLevel(const int16_t* data, size_t samples);

    // Reset the internal neural VAD state (e.g. when a listening session ends).
    void Reset();

    // True if the mic input is currently detected as speech.
    bool speaking() const { return speaking_.load(); }

    // Current input level in percent (0-100), derived from RMS.
    int level() const { return level_.load(); }

private:
    std::atomic<bool> speaking_{false};
    std::atomic<int> level_{0};

    // Legacy energy hysteresis state (used when no neural model is loaded).
    int silent_frames_ = 0;

#if defined(XZ_BUILD_WAKE_WORD) && XZ_BUILD_WAKE_WORD
    const SherpaOnnxVoiceActivityDetector* neural_vad_ = nullptr;
    bool neural_ready_ = false;
    int neural_silent_frames_ = 0;  // consecutive sub-gate frames
    int neural_feed_frames_ = 0;    // consecutive fed frames w/o detected speech
    double pre_gate_db_ = -50.0;    // energy pre-gate (dBFS), configured
    float silero_threshold_ = 0.25f; // Silero speech threshold, configured
    std::vector<float> float_buf_;  // int16 -> float conversion scratch
#endif
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VAD_H
