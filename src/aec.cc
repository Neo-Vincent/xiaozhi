#include "aec.h"

#include <modules/audio_processing/include/audio_processing.h>

#include <cstring>
#include <memory>

#include "log.h"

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
        XZ_LOGE("[aec] AudioProcessingBuilder::Create() returned null");
        return false;
    }

    AudioProcessing::Config config = apm->GetConfig();
    config.pipeline.maximum_internal_processing_rate = 48000;
    config.echo_canceller.enabled = enable_aec;    // AEC3 (or off: NS-only)
    // Full AEC3, NOT AECM. The ARM build of the WebRTC APM library in
    // third_party/webrtc-apm-android returns -11 from ProcessStream when
    // mobile_mode (AECM) is enabled, both at 16 kHz and 48 kHz. Because the
    // capture path processes in place and ignored the return code, the failure
    // was silent: the mic buffer passed through unchanged (measured on the R1:
    // the AEC WAV dump was exactly raw * mic_gain). Full AEC3 returns 0 and
    // cancels ~30 dB of a synthetic linear echo on the same library. The old
    // AECM choice was made to preserve near-end speech during double-talk; with
    // AEC3 we keep the near-end intact by leaving AGC/transient suppression off
    // and NS at kLow.
    config.echo_canceller.mobile_mode = false;     // AEC3, not AECM
    config.echo_canceller.export_linear_aec_output = false;
    config.high_pass_filter.enabled = true;
    // NOTE: gain_controller1 (AGC) is DISABLED. Its kFixedDigital mode applies a
    // level-control gain that distorted the wake-word acoustic features enough
    // that the KWS stopped detecting 你好小智 (measured on the R1: with
    // GC on, KWS missed every time; with it off, detection is reliable). AEC3
    // echo cancellation does not need GC; disable it to keep the near-end speech
    // (and hence the KWS input) acoustically intact.
    config.gain_controller1.enabled = false;
    config.noise_suppression.enabled = true;
    // kLow (not kModerate): the R1's far-field mic has low SNR, and WebRTC's
    // moderate NS measurably suppressed near-end speech by ~15 dB (WAV dump
    // comparison: raw+18 dB gain was -26 dB but the NS output was -42 dB).
    // kLow cleans the noise floor without eating the speaker's voice.
    config.noise_suppression.level =
        AudioProcessing::Config::NoiseSuppression::kLow;
    config.voice_detection.enabled = false;
    // Transient suppression off: it targets keyboard-tap / click-like bursts
    // (none on the R1), and with the weak far-field mic it can mis-process the
    // onset of near-end speech. AEC3's own echo path does not need it.
    config.transient_suppression.enabled = false;
    apm->ApplyConfig(config);

    StreamConfig input(sample_rate_, 1);
    ProcessingConfig pconfig;
    pconfig.input_stream() = input;
    pconfig.output_stream() = input;
    pconfig.reverse_input_stream() = input;
    pconfig.reverse_output_stream() = input;
    if (apm->Initialize(pconfig) != 0) {
        XZ_LOGE("[aec] AudioProcessing::Initialize failed (rate=%d, frame=%d, aec=%d)",
                sample_rate_, frame_duration_ms_, enable_aec ? 1 : 0);
        delete apm;
        return false;
    }

    apm_ = apm;
    initialized_ = true;
    XZ_LOGI("[aec] initialized (rate=%d, frame=%d, aec=%d, 10ms=%d)",
            sample_rate_, frame_duration_ms_, enable_aec ? 1 : 0, frame_samples_);
    return true;
}

void Aec::ProcessRender(const int16_t* data, size_t samples) {
    if (apm_ == nullptr || data == nullptr || samples == 0) {
        return;
    }
    auto* apm = static_cast<AudioProcessing*>(apm_);
    StreamConfig sc(sample_rate_, 1);
    std::vector<int16_t> out(samples);
    int rc = apm->ProcessReverseStream(data, sc, sc, out.data());
    if (rc != 0) {
        static int warned = 0;
        if (warned++ < 5) XZ_LOGW("[aec] ProcessReverseStream failed rc=%d", rc);
    }
}

void Aec::ProcessCapture(int16_t* data, size_t samples) {
    if (apm_ == nullptr || data == nullptr || samples == 0) {
        return;
    }
    auto* apm = static_cast<AudioProcessing*>(apm_);
    StreamConfig sc(sample_rate_, 1);
    // NOTE: in-place. If ProcessStream fails it returns before writing the
    // output, so the buffer is left unchanged (raw echo passes through). That
    // silent failure is why the return code is checked and logged here.
    int rc = apm->ProcessStream(data, sc, sc, data);
    if (rc != 0) {
        static int warned = 0;
        if (warned++ < 5) XZ_LOGW("[aec] ProcessStream failed rc=%d (raw passthrough)", rc);
    }
}

void Aec::Reset() {
    if (apm_ == nullptr) {
        return;
    }
    auto* apm = static_cast<AudioProcessing*>(apm_);
    apm->Initialize();
}

}  // namespace xzcli
