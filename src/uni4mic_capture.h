#ifndef XIAOZHI_CLI_UNI4MIC_CAPTURE_H
#define XIAOZHI_CLI_UNI4MIC_CAPTURE_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace xzcli {

// Capture client for the R1's 4-mic front-end. A normal Android app cannot open
// /dev/snd (SELinux untrusted_app), so the actual card1 capture + Unisound
// beamforming runs in a root helper (tools/uni4mic_helper.c) that streams 16 kHz
// mono int16 PCM over a localhost TCP socket.
//
// This class is the client + supervisor: it connects to 127.0.0.1:port, reads
// PCM, chunks it into `frame_samples` and hands it to the capture callback. If
// the helper is not reachable it (re)starts it via `su -c '<helper> <port>'`
// (needs Magisk root granted to the app) and reconnects on stream drop.
//
// Playback / AEC render stay on OpenSL. If the app has no root the helper can
// never start; the caller then falls back to the OpenSL recorder.
class Uni4MicCapture {
public:
    using Callback = std::function<void(const int16_t* data, size_t samples)>;

    Uni4MicCapture();
    ~Uni4MicCapture();
    Uni4MicCapture(const Uni4MicCapture&) = delete;
    Uni4MicCapture& operator=(const Uni4MicCapture&) = delete;

    // Connect to the helper on 127.0.0.1:port; if unreachable and helper_path is
    // non-empty, (re)start it via su. Only 16 kHz is supported. Returns true if
    // connected.
    bool Open(int sample_rate, size_t frame_samples, int port, const std::string& helper_path);

    void Start(Callback cb);
    void Stop();

    // Send app playback PCM (mono, 16 kHz) to the helper as the software echo
    // reference for its in-helper AEC (helper env UNI4MIC_SW_AEC=1). Connects
    // lazily to 127.0.0.1:(port+1), chunks to frame_samples_ and sends. Safe to
    // call from playback/prompt threads; returns false if unavailable.
    bool SendReference(const int16_t* data, size_t samples);

    bool opened() const { return opened_; }
    // Live socket state (false while the helper is down / reconnecting).
    bool connected() const { return connected_.load(); }

private:
    bool Connect();
    bool SpawnHelper();
    bool ConnectRef();
    void ThreadMain();
    void Emit(const int16_t* data, size_t samples);

    bool opened_ = false;
    int sample_rate_ = 16000;
    size_t frame_samples_ = 960;
    int port_ = 0;
    std::string helper_path_;
    int fd_ = -1;
    std::atomic<bool> connected_{false};

    // Upstream AEC reference socket (app playback -> helper), port_ + 1.
    int ref_fd_ = -1;
    std::mutex ref_mutex_;
    std::vector<int16_t> ref_pending_;

    std::thread thread_;
    std::atomic<bool> running_{false};
    Callback cb_;
    std::vector<int16_t> pending_;  // carry buffer for frame_samples chunking
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_UNI4MIC_CAPTURE_H
