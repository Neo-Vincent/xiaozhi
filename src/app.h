#ifndef XIAOZHI_CLI_APP_H
#define XIAOZHI_CLI_APP_H

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "aec.h"
#include "aec_calib.h"
#include "config.h"
#include "vad.h"
#include "config_server.h"
#include "http_server.h"
#include "opus_codec.h"
#include "protocol.h"
#include "wake_word.h"
#include "mcp/mcp_server.h"
#include "mcp/media_player.h"
#include "mcp/bluetooth.h"

namespace xzcli {

enum class DeviceState {
    kIdle,
    kConnecting,
    kListening,
    kSpeaking,
    kAborting,
};

// Top-level application: wires protocol, audio, AEC, wake word together.
class App {
public:
    explicit App(const Config& config);
    ~App();

    App(const App&) = delete;
    App& operator=(const App&) = delete;

    // Runs the CLI loop (blocking). Returns 0 on clean exit.
    int Run();

    // Stop the main loop (thread-safe); Run() will return shortly after.
    void RequestStop() { running_ = false; }
    bool running() const { return running_; }

    // Start/stop a listening session (thread-safe).
    void StartListening(ListeningMode mode = kListeningModeAutoStop);
    void StopListening();

    // Send a text message to the server (chat). Returns false if not connected.
    bool SendChatText(const std::string& text);

    // Run an AEC echo-path calibration (plays a test burst, measures the mic
    // echo delay, updates aec_render_delay_ms and persists it). Blocks up to
    // ~8 s. Returns the measured delay in ms (>= 0), or -1 with *error set.
    int RunAecCalibration(std::string* error);
    bool AecCalibrating() const { return calib_ && calib_->calibrating(); }

private:
    void InitAudio();
    void InitProtocol();
    void InitMcp();
    void StartWakeWord();
    void StopWakeWord();
    void AudioCaptureHandler(const int16_t* data, size_t samples);
    void FeedAecRender();
    void OpenWavDump();
    void CloseWavDump();
    void ProtocolPollLoop();
    void KeyboardLoop();
    void HandleServerJson(const cJSON* root);
    void SetState(DeviceState s);
    void ResetAudioStreams();
    void RunEncoderLoop();

    Config config_;
    std::unique_ptr<AudioIO> audio_;
    std::unique_ptr<Aec> aec_;
    std::unique_ptr<AecCalibrator> calib_;
    VadDetector vad_;  // local VAD + mic level for the web status page
    std::unique_ptr<OpusCodec> encoder_;
    std::unique_ptr<OpusCodec> decoder_;
    std::unique_ptr<Protocol> protocol_;
    std::unique_ptr<WakeWordEngine> wake_word_;
    std::unique_ptr<HttpServer> http_server_;
    std::unique_ptr<ConfigServer> config_server_;
    std::unique_ptr<McpServer> mcp_server_;
    std::unique_ptr<IMediaPlayer> media_player_;
    std::unique_ptr<IBluetooth> bluetooth_;

    std::atomic<DeviceState> state_{DeviceState::kIdle};
    std::atomic<bool> running_{true};
    std::atomic<bool> wake_word_enabled_{false};

    // Audio-thread-only: consecutive silent idle frames since the last speech
    // burst; used to decide when to reset the wake-word detector (see
    // AudioCaptureHandler).
    int idle_silent_frames_ = 0;

    // VAD-trigger mode state (--vad-trigger): consecutive non-speaking frames
    // while listening, before auto-stopping. Reset whenever speech resumes.
    int vad_listen_silent_frames_ = 0;
    // Earliest steady-clock ms before the VAD may trigger a new listening
    // session again (disarm window right after TTS finishes, to skip the echo
    // tail). 0 = no restriction.
    std::atomic<int64_t> vad_rearm_at_ms_{0};

    // Debug mic PCM dump (16k mono WAV). Written from the audio capture thread
    // only; header is patched with the real data size on close. The raw dump
    // holds the pre-AEC capture for comparison against the processed signal.
    FILE* dump_wav_ = nullptr;
    size_t dump_wav_samples_ = 0;
    FILE* dump_raw_wav_ = nullptr;
    size_t dump_raw_wav_samples_ = 0;

    // AEC render reference (far-end/TTS PCM). The OpenSL playback pipeline
    // buffers audio (play_pending_ + OpenSL queue + HAL latency), so the echo
    // of a render frame reaches the mic well after it is decoded. The render
    // frames are queued here and fed to the AEC from the capture thread after
    // `aec_render_delay_ms` of delay, aligning the reference with the echo.
    // This also serializes ProcessRender/ProcessCapture on one thread (WebRTC
    // APM is not thread-safe; the previous cross-thread calls caused chopping).
    std::mutex render_mutex_;
    std::deque<int16_t> render_queue_;
    std::vector<int16_t> aec_render_buf_;

    // Audio thread -> encoder queue.
    std::mutex pcm_mutex_;
    std::vector<int16_t> pcm_queue_;
    std::thread encoder_thread_;

    std::thread poll_thread_;
    std::thread keyboard_thread_;

    // Playback side (server audio -> decoder -> audio out).
    std::mutex decoder_mutex_;
    std::unique_ptr<OpusCodec> decode_codec_;
    std::vector<int16_t> decode_pcm_;

    // Chat history for the /chat web page. role = "user" / "assistant".
    struct ChatEntry {
        std::string role;
        std::string text;
        std::string emotion;  // emotion emoji attached to a user message
    };
    std::mutex chat_mutex_;
    std::vector<ChatEntry> chat_history_;
    // Ring cursor: the last chat_history_.size() - chat_done_ entries are the
    // assistant's streaming replies not yet fully received.
    size_t chat_done_ = 0;

    bool audio_started_ = false;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_APP_H
