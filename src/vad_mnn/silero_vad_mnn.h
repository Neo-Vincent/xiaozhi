#ifndef XIAOZHI_CLI_VAD_MNN_SILERO_VAD_MNN_H
#define XIAOZHI_CLI_VAD_MNN_SILERO_VAD_MNN_H

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <MNN/expr/Module.hpp>

namespace xzcli {

// Streaming Silero VAD running on MNN.
//
// Port of sherpa-onnx's SileroVadModel + VoiceActivityDetector (Apache-2.0),
// trimmed to the live "is speech detected" state that VadDetector needs (the
// speech-segment queue is not used). The model is a streamed LSTM and is
// exported to MNN from the classic Silero v4 ONNX (16 kHz):
//
//   input (1, 512) float, sr () int32, h (2, 1, 64) float, c (2, 1, 64) float
//   -> output (1, 1) float, hn (2, 1, 64) float, cn (2, 1, 64) float
//
// Each RunModel() call consumes one 512-sample window and carries h/c forward.
// AcceptWaveform() frames arbitrary-length input into those windows and applies
// the sherpa speech/silence hysteresis (min_speech_duration / min_silence_duration)
// to produce the final speech decision.
class MnnSileroVad {
public:
    MnnSileroVad();
    ~MnnSileroVad();

    // Load the MNN model (silero_vad.mnn). Only 16 kHz is supported by the v4
    // model; `num_threads` is accepted for API symmetry (MNN uses its global
    // executor thread count). `threshold` is the Silero speech probability
    // threshold (0..1); a lower value is more sensitive. Returns false when the
    // model cannot be loaded.
    bool Init(const std::string& model_path, int sample_rate = 16000,
              int num_threads = 1, float threshold = 0.25f);

    // Drop the LSTM state and the speech-segmentation state. The framing buffer
    // is kept so a running window is not split across a reset.
    void Reset();

    // Feed any number of mono float samples in [-1, 1]. Returns true if speech
    // is currently detected (i.e. an utterance is in progress).
    bool AcceptWaveform(const float* samples, int32_t n);

    bool speech() const { return start_ != -1; }
    bool ready() const { return ready_; }
    int window_size() const { return window_size_; }

private:
    float RunModel(const float* samples, int32_t n);
    bool IsSpeechWindow(const float* samples, int32_t n);
    void ResetStates();

    std::shared_ptr<MNN::Express::Module> module_;
    std::shared_ptr<MNN::Express::Executor::RuntimeManager> runtime_;
    bool ready_ = false;

    int sample_rate_ = 16000;
    int window_size_ = 512;  // model window per call (16 kHz)
    float threshold_ = 0.25f;
    int32_t min_silence_samples_ = 0;
    int32_t min_speech_samples_ = 0;

    // LSTM state, shape (2, 1, 64), flattened.
    std::vector<float> h_;
    std::vector<float> c_;

    // Per-window speech/silence hysteresis state.
    bool triggered_ = false;
    int32_t current_sample_ = 0;
    int32_t temp_start_ = 0;
    int32_t temp_end_ = 0;

    // Framing buffer for arbitrary-length AcceptWaveform() input.
    std::vector<float> last_;
    // -1 = no speech in progress; otherwise an utterance is active.
    int32_t start_ = -1;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VAD_MNN_SILERO_VAD_MNN_H
