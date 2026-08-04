#ifndef XIAOZHI_CLI_APP_H
#define XIAOZHI_CLI_APP_H

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "aec.h"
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
    void StartListening();
    void StopListening();

    // Send a text message to the server (chat). Returns false if not connected.
    bool SendChatText(const std::string& text);

private:
    void InitAudio();
    void InitProtocol();
    void InitMcp();
    void StartWakeWord();
    void StopWakeWord();
    void AudioCaptureHandler(const int16_t* data, size_t samples);
    void ProtocolPollLoop();
    void KeyboardLoop();
    void HandleServerJson(const cJSON* root);
    void SetState(DeviceState s);
    void ResetAudioStreams();
    void RunEncoderLoop();

    Config config_;
    std::unique_ptr<AudioIO> audio_;
    std::unique_ptr<Aec> aec_;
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
