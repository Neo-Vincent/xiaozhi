#include "vad.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(XZ_BUILD_WAKE_WORD) && XZ_BUILD_WAKE_WORD
#include "sherpa-onnx/c-api/c-api.h"
#endif

namespace xzcli {

namespace {
// RMS (dBFS) below which a frame is treated as true silence: the neural VAD is
// skipped entirely. Chosen far below normal speech (and below the old -42 dBFS
// speech gate) so it only gates digital/near silence, keeping idle CPU ~free.
// The Silero VAD then does the real speech-vs-noise decision on anything with
// actual energy. The threshold is config-driven (vad_pre_gate_db); its default
// is -50 dBFS carried by VadDetector::pre_gate_db_.

// Consecutive sub-gate frames before "speaking" falls back to false and the
// neural VAD is reset. 8 * 60 ms ~= 0.5 s of hangover, close to the ESP32's
// vad_min_noise_ms=100 + segment logic behavior.
constexpr int kNeuralHangoverFrames = 8;

// If audio stays above the pre-gate but the neural VAD reports no speech for
// this many consecutive frames (60 ms each), it is background noise, not a
// speech utterance. Reset the neural VAD so sherpa's internal circular buffer
// (which grows on overflow) cannot balloon during hours of continuous noise
// or music. 50 * 60 ms = 3 s.
constexpr int kNeuralResetNoSpeechFrames = 50;

constexpr double kFullScale = 32768.0;
}  // namespace

bool VadDetector::Init(const std::string& model_path, int sample_rate,
                       int frame_duration_ms, double pre_gate_db,
                       float silero_threshold) {
#if defined(XZ_BUILD_WAKE_WORD) && XZ_BUILD_WAKE_WORD
    if (neural_ready_) {
        pre_gate_db_ = pre_gate_db;
        silero_threshold_ = silero_threshold;
        return true;
    }
    pre_gate_db_ = pre_gate_db;
    silero_threshold_ = silero_threshold;
    if (model_path.empty()) {
        return false;
    }

    SherpaOnnxVadModelConfig config;
    std::memset(&config, 0, sizeof(config));
    config.silero_vad.model = model_path.c_str();
    config.silero_vad.threshold = silero_threshold_;
    // Keep the speech-onset latency small so the wake-word KWS (which is gated
    // on speaking()) still sees nearly the whole keyword; 0.1 s still rejects
    // short noise blips.
    config.silero_vad.min_speech_duration = 0.1f;
    config.silero_vad.min_silence_duration = 0.24f;
    config.silero_vad.max_speech_duration = 10.0f;
    config.silero_vad.window_size = 512;
    config.sample_rate = sample_rate;
    config.num_threads = 1;
    config.provider = "cpu";
    config.debug = 0;

    // We only use live speech state (SherpaOnnxVoiceActivityDetectorDetected),
    // not the queued segments. 10 s covers a normal utterance without the
    // internal circular buffer auto-growing (which would print warnings);
    // pathological cases are bounded by the stale-feed reset above.
    neural_vad_ = SherpaOnnxCreateVoiceActivityDetector(&config, 10.0f);
    if (neural_vad_ == nullptr) {
        std::fprintf(stderr, "[vad] failed to load Silero VAD model: %s\n",
                     model_path.c_str());
        return false;
    }
    neural_ready_ = true;
    Reset();
    std::fprintf(stderr, "[vad] neural VAD (Silero) ready: %s\n", model_path.c_str());
    return true;
#else
    (void)model_path;
    (void)sample_rate;
    (void)frame_duration_ms;
    (void)pre_gate_db;
    (void)silero_threshold;
    return false;
#endif
}

void VadDetector::UpdateLevel(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) {
        return;
    }
    // RMS of the frame + level meter (-60..0 dBFS -> 0..100%).
    double sum_sq = 0.0;
    for (size_t i = 0; i < samples; i++) {
        const double v = static_cast<double>(data[i]);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples));
    const double db = 20.0 * std::log10((rms + 1e-9) / kFullScale);
    double pct = (db + 60.0) * (100.0 / 60.0);
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    level_.store(static_cast<int>(pct + 0.5));
}

void VadDetector::Process(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) {
        return;
    }

    UpdateLevel(data, samples);

    // RMS of the frame (for the speech pre-gate below).
    double sum_sq = 0.0;
    for (size_t i = 0; i < samples; i++) {
        const double v = static_cast<double>(data[i]);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples));
    const double db = 20.0 * std::log10((rms + 1e-9) / kFullScale);

#if defined(XZ_BUILD_WAKE_WORD) && XZ_BUILD_WAKE_WORD
    if (neural_ready_ && neural_vad_ != nullptr) {
        if (db >= pre_gate_db_) {
            // Real audio energy: run the neural VAD on this frame.
            if (float_buf_.size() < samples) {
                float_buf_.resize(samples);
            }
            for (size_t i = 0; i < samples; i++) {
                float_buf_[i] = static_cast<float>(data[i]) / 32768.0f;
            }
            SherpaOnnxVoiceActivityDetectorAcceptWaveform(
                neural_vad_, float_buf_.data(), static_cast<int32_t>(samples));
            const bool detected =
                SherpaOnnxVoiceActivityDetectorDetected(neural_vad_) != 0;
            if (detected) {
                neural_feed_frames_ = 0;
            } else if (++neural_feed_frames_ > kNeuralResetNoSpeechFrames) {
                // Sustained energy with no speech: background noise. Cap the
                // internal buffer growth by resetting the detector.
                SherpaOnnxVoiceActivityDetectorReset(neural_vad_);
                neural_feed_frames_ = 0;
            }
            speaking_.store(detected);
            neural_silent_frames_ = 0;
        } else if (neural_silent_frames_ < kNeuralHangoverFrames) {
            // Quiet frame inside a short pause: keep the current speaking state
            // (hangover) without running the neural VAD.
            neural_silent_frames_++;
        } else {
            // Sustained silence: close the utterance. The neural VAD never sees
            // these silent frames (pre-gate), so without an explicit reset its
            // internal segment state would keep reporting speech forever.
            speaking_.store(false);
            SherpaOnnxVoiceActivityDetectorReset(neural_vad_);
        }
        return;
    }
#endif

    // Fallback (no neural model): legacy energy hysteresis.
    constexpr double kSpeechDb = -42.0;
    constexpr double kSilenceDb = -48.0;
    constexpr int kHangoverFrames = 3;
    if (db >= kSpeechDb) {
        speaking_.store(true);
        silent_frames_ = 0;
    } else if (db < kSilenceDb) {
        if (silent_frames_ < kHangoverFrames) {
            silent_frames_++;
        }
        if (silent_frames_ >= kHangoverFrames) {
            speaking_.store(false);
        }
    }
}

void VadDetector::Reset() {
#if defined(XZ_BUILD_WAKE_WORD) && XZ_BUILD_WAKE_WORD
    if (neural_ready_ && neural_vad_ != nullptr) {
        SherpaOnnxVoiceActivityDetectorReset(neural_vad_);
    }
    neural_silent_frames_ = 0;
    neural_feed_frames_ = 0;
#endif
    silent_frames_ = 0;
    speaking_.store(false);
}

}  // namespace xzcli
