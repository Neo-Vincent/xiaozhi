#include "vad.h"

#include <cmath>
#include <cstdio>
#include <cstring>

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
// speech utterance. Reset the neural VAD so its internal LSTM/framing state
// cannot drift during hours of continuous noise or music. 50 * 60 ms = 3 s.
constexpr int kNeuralResetNoSpeechFrames = 50;

constexpr double kFullScale = 32768.0;
}  // namespace

bool VadDetector::Init(const std::string& model_path, int sample_rate,
                       int frame_duration_ms, double pre_gate_db,
                       float silero_threshold) {
    (void)frame_duration_ms;
#if defined(XZ_USE_MNN_VAD) && XZ_USE_MNN_VAD
    if (neural_ready_) {
        // Already initialized; keep the new gate. The threshold cannot be
        // changed without reloading in the MNN wrapper, so it is only applied
        // on the first Init.
        pre_gate_db_ = pre_gate_db;
        return true;
    }
    pre_gate_db_ = pre_gate_db;
    if (model_path.empty()) {
        return false;
    }
    if (!neural_vad_.Init(model_path, sample_rate, /*num_threads=*/1,
                          silero_threshold)) {
        return false;
    }
    neural_ready_ = true;
    Reset();
    return true;
#else
    (void)model_path;
    (void)sample_rate;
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
    // Serialize against Reset() (event-loop thread). UpdateLevel() only touches
    // the atomic level_ and is called below without re-locking (no recursion).
    std::lock_guard<std::mutex> lock(mutex_);

    UpdateLevel(data, samples);

    // RMS of the frame (for the speech pre-gate below).
    double sum_sq = 0.0;
    for (size_t i = 0; i < samples; i++) {
        const double v = static_cast<double>(data[i]);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples));
    const double db = 20.0 * std::log10((rms + 1e-9) / kFullScale);

#if defined(XZ_USE_MNN_VAD) && XZ_USE_MNN_VAD
    if (neural_ready_ && neural_vad_.ready()) {
        if (db >= pre_gate_db_) {
            // Real audio energy: run the neural VAD on this frame.
            if (float_buf_.size() < samples) {
                float_buf_.resize(samples);
            }
            for (size_t i = 0; i < samples; i++) {
                float_buf_[i] = static_cast<float>(data[i]) / 32768.0f;
            }
            const bool detected =
                neural_vad_.AcceptWaveform(float_buf_.data(),
                                           static_cast<int32_t>(samples));
            detected_.store(detected);
            if (detected) {
                neural_feed_frames_ = 0;
            } else if (++neural_feed_frames_ > kNeuralResetNoSpeechFrames) {
                // Sustained energy with no speech: background noise. Cap state
                // drift/framing growth by resetting the detector.
                neural_vad_.Reset();
                neural_feed_frames_ = 0;
            }
            speaking_.store(detected);
            neural_silent_frames_ = 0;
        } else if (neural_silent_frames_ < kNeuralHangoverFrames) {
            // Quiet frame inside a short pause: keep the current speaking state
            // (hangover) without running the neural VAD. raw detected() drops
            // immediately so the uplink gate does not mistake the hangover for
            // fresh speech.
            detected_.store(false);
            neural_silent_frames_++;
        } else {
            // Sustained silence: close the utterance. The neural VAD never sees
            // these silent frames (pre-gate), so without an explicit reset its
            // internal segment state would keep reporting speech forever.
            detected_.store(false);
            speaking_.store(false);
            neural_vad_.Reset();
        }
        return;
    }
#endif

    // Fallback (no neural model): legacy energy hysteresis.
    constexpr double kSpeechDb = -42.0;
    constexpr double kSilenceDb = -48.0;
    constexpr int kHangoverFrames = 3;
    detected_.store(db >= kSpeechDb);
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
    std::lock_guard<std::mutex> lock(mutex_);
#if defined(XZ_USE_MNN_VAD) && XZ_USE_MNN_VAD
    if (neural_ready_) {
        neural_vad_.Reset();
    }
    neural_silent_frames_ = 0;
    neural_feed_frames_ = 0;
#endif
    silent_frames_ = 0;
    speaking_.store(false);
    detected_.store(false);
}

}  // namespace xzcli
