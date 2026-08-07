#include "aec.h"

#include <modules/audio_processing/include/audio_processing.h>

#include <cstring>
#include <memory>

namespace xzcli {

using webrtc::AudioProcessing;
using webrtc::AudioProcessingBuilder;
using webrtc::ProcessingConfig;
using webrtc::StreamConfig;

Aec::Aec() = default;

Aec::~Aec() {
    if (apm_ != nullptr) {
        auto* apm = static_cast<AudioProcessing*>(apm_);
        delete apm;
        apm_ = nullptr;
    }
}

bool Aec::Init(int sample_rate, int frame_duration_ms, bool enable_aec) {
    if (apm_ != nullptr) {
        delete static_cast<AudioProcessing*>(apm_);
        apm_ = nullptr;
    }

    sample_rate_ = sample_rate;
    frame_duration_ms_ = frame_duration_ms;
    // WebRTC APM processes audio in fixed 10 ms internal blocks. Feeding it
    // larger frames (e.g. the 60 ms app frame) makes the AEC/NS modules a
    // no-op (measured on the R1 capture: noise floor unchanged), so the
    // processing frame is always 10 ms = sample_rate/100 samples regardless of
    // the app frame duration. Callers must slice their buffers accordingly.
    frame_samples_ = sample_rate / 100;  // 10 ms
    aec_enabled_ = enable_aec;

    AudioProcessingBuilder builder;
    auto* apm = builder.Create();
    if (apm == nullptr) {
        return false;
    }

    AudioProcessing::Config config = apm->GetConfig();
    config.pipeline.maximum_internal_processing_rate = 48000;
    config.echo_canceller.enabled = enable_aec;    // AEC3 (or off: NS-only)
    config.echo_canceller.mobile_mode = false;     // full AEC3 (not AECM)
    config.echo_canceller.export_linear_aec_output = false;
    config.high_pass_filter.enabled = true;
    // NOTE: gain_controller1 (AGC) is DISABLED. Its kFixedDigital mode applies a
    // level-control gain that distorted the wake-word acoustic features enough
    // that sherpa-onnx KWS stopped detecting 你好小智 (measured on the R1: with
    // GC on, KWS missed every time; with it off, detection is reliable). AEC3
    // echo cancellation does not need GC; disable it to keep the near-end speech
    // (and hence the KWS input) acoustically intact.
    config.gain_controller1.enabled = false;
    config.noise_suppression.enabled = true;
    config.noise_suppression.level =
        AudioProcessing::Config::NoiseSuppression::kModerate;
    config.voice_detection.enabled = false;
    config.transient_suppression.enabled = true;
    apm->ApplyConfig(config);

    StreamConfig input(sample_rate_, 1);
    ProcessingConfig pconfig;
    pconfig.input_stream() = input;
    pconfig.output_stream() = input;
    pconfig.reverse_input_stream() = input;
    pconfig.reverse_output_stream() = input;
    if (apm->Initialize(pconfig) != 0) {
        delete apm;
        return false;
    }

    apm_ = apm;
    initialized_ = true;
    return true;
}

void Aec::ProcessRender(const int16_t* data, size_t samples) {
    if (apm_ == nullptr || data == nullptr || samples == 0) {
        return;
    }
    auto* apm = static_cast<AudioProcessing*>(apm_);
    StreamConfig sc(sample_rate_, 1);
    std::vector<int16_t> out(samples);
    apm->ProcessReverseStream(data, sc, sc, out.data());
}

void Aec::ProcessCapture(int16_t* data, size_t samples) {
    if (apm_ == nullptr || data == nullptr || samples == 0) {
        return;
    }
    auto* apm = static_cast<AudioProcessing*>(apm_);
    StreamConfig sc(sample_rate_, 1);
    apm->ProcessStream(data, sc, sc, data);
}

}  // namespace xzcli
