#ifndef XIAOZHI_CLI_AUDIO_IO_RESPEAKER_H
#define XIAOZHI_CLI_AUDIO_IO_RESPEAKER_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_io.h"

namespace xzcli {

// Audio I/O backend for the Seeed ReSpeaker Core v2 (RK3229, 6-mic circular
// array) using the board's librespeaker SDK for the capture front-end:
//
//   PulseCollectorNode (8ch @48k -> 16k)
//        -> VepAecBeamformingNode (Alango AEC + beamforming + NR, ref ch 6)
//        -> SelectorNode (pick the single beam, channel 0)
//
// The VEP node uses the hardware loopback reference channel (ch 6 of the 8-ch
// capture) for echo cancellation, so the SDK does the AEC/NS/BF the same way
// `respeakerd` does. This backend therefore does NOT use WebRTC APM; the app
// runs with use_aec/use_ns off and consumes the already-clean mono beam.
//
// Playback goes through ALSA's `default` PCM, which on this image is the
// PulseAudio plugin (PulseAudio owns the rk3228 output and is also required by
// the SDK's PulseCollectorNode). PCM is software-scaled for the volume control.
class RespeakerAudioIO : public AudioIO {
public:
    RespeakerAudioIO();
    ~RespeakerAudioIO() override;

    bool Init(int sample_rate, size_t frame_samples) override;
    void SetCaptureCallback(CaptureCallback cb) override;
    bool Start() override;
    void Stop() override;
    bool Play(const int16_t* data, size_t samples) override;
    void FlushPlayback() override;
    void SetDevices(const std::string& capture, const std::string& playback) override;
    void SetPlaybackRate(int rate) override { (void)rate; }
    void SetVolume(int percent) override;
    int Volume() const override { return volume_.load(); }

    // The librespeaker VEP front-end cancels the speaker echo (Alango AEC with
    // the hardware loopback reference), so the PCM we consume is already clean.
    // This enables full-duplex / barge-in even though config_.use_aec is false.
    bool echo_cancelled() const override { return true; }

private:
    bool BuildChain();
    bool OpenPlayback();
    void ClosePlayback();
    void CaptureLoop();
    void PlaybackLoop();

    // Opaque librespeaker objects (kept as void* so this header stays free of
    // the SDK headers, which only exist on the ReSpeaker build host).
    void* rs_ = nullptr;         // respeaker::ReSpeaker*
    void* collector_ = nullptr;  // respeaker::PulseCollectorNode*
    void* vep_ = nullptr;        // respeaker::VepAecBeamformingNode*
    void* selector_ = nullptr;   // respeaker::SelectorNode*

    CaptureCallback capture_cb_;
    std::string capture_device_;
    std::string playback_device_;

    std::atomic<bool> running_{false};
    // True once the librespeaker chain has been started (so Stop() only tears
    // down a chain that actually runs).
    bool started_ = false;
    // Passed to ReSpeaker::Start(); set to true to ask the chain threads to
    // exit. Plain bool by SDK contract.
    bool interrupt_ = false;
    std::thread capture_thread_;
    std::thread playback_thread_;

    // ALSA playback handle (void* = snd_pcm_t*).
    void* pcm_ = nullptr;
    int play_rate_ = 16000;

    std::mutex play_mutex_;
    std::condition_variable play_cv_;
    std::deque<int16_t> play_pending_;
    // Cap the pending playback so a stalled output can't grow it without bound
    // (~2 s at 16 kHz).
    static constexpr size_t kMaxPendingSamples = 32000;

    std::atomic<int> volume_{50};
    // Set while FlushPlayback() drains; the playback thread drops stale chunks.
    std::atomic<bool> flush_gen_touched_{false};
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_AUDIO_IO_RESPEAKER_H