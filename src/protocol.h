#ifndef XIAOZHI_CLI_PROTOCOL_H
#define XIAOZHI_CLI_PROTOCOL_H

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "websocket.h"
#include "cJSON.h"

namespace xzcli {

struct AudioStreamPacket {
    int sample_rate = 0;
    int frame_duration = 0;
    uint32_t timestamp = 0;
    std::vector<uint8_t> payload;
};

// Packed binary protocol v2/v3 wire formats (see docs/websocket.md).
struct BinaryProtocol2 {
    uint16_t version;
    uint16_t type;          // 0: OPUS, 1: JSON
    uint32_t reserved;
    uint32_t timestamp;     // ms, for server-side AEC
    uint32_t payload_size;
    uint8_t payload[];
} __attribute__((packed));

struct BinaryProtocol3 {
    uint8_t type;
    uint8_t reserved;
    uint16_t payload_size;
    uint8_t payload[];
} __attribute__((packed));

enum ListeningMode {
    kListeningModeAutoStop,
    kListeningModeManualStop,
    kListeningModeRealtime,
};

// Server-side events delivered to the application.
struct ServerMessage {
    std::string type;       // tts / stt / llm / mcp / system / alert / custom
    cJSON* root = nullptr;  // valid only during the callback: freed by protocol.cc
                            // right after the handler returns (do NOT retain it)
};

class Protocol {
public:
    Protocol();
    ~Protocol();

    Protocol(const Protocol&) = delete;
    Protocol& operator=(const Protocol&) = delete;

    // Connect and complete the hello handshake. Blocks until server hello or timeout.
    bool Connect(const std::string& url, const std::string& token,
                 const std::string& device_id, const std::string& client_id,
                 int version = 1, int timeout_ms = 10000);

    void Close();

    // Validate a v2/v3 binary frame payload size against the received length.
    // Exposed as static for unit testing: the v2 check must not overflow on
    // 32-bit (psize is uint32; `sizeof + psize` would wrap for 0xFFFFFFF0).
    static bool ValidV2Frame(size_t len, uint32_t psize);
    static bool ValidV3Frame(size_t len, uint16_t psize);

    bool IsConnected() const { return connected_.load(); }
    bool IsAudioChannelOpened() const {
        return connected_.load() && !error_occurred_.load();
    }

    // Declare (or not) the server-side AEC capability in the hello message.
    // Semantics match xiaozhi-esp32: `features.aec=true` means the *server*
    // runs the echo canceller (the device must then send the downlink timestamp
    // with each uplink frame so the server can align its echo reference), and it
    // is mutually exclusive with the device-side AEC. Call before Connect();
    // read on the network thread while building the hello.
    void SetServerAec(bool enabled) { server_aec_.store(enabled); }

    int server_sample_rate() const { return server_sample_rate_; }
    int server_frame_duration() const { return server_frame_duration_; }
    // Returns a copy: session_id_ is written on the poll thread (server hello)
    // and read from the HTTP/MCP threads, so it is guarded by session_mutex_.
    std::string session_id() const;
    int version() const { return version_.load(); }

    // Callbacks. Invoked from Poll().
    void OnIncomingAudio(std::function<void(std::unique_ptr<AudioStreamPacket>)> cb);
    void OnIncomingJson(std::function<void(const cJSON*)> cb);
    void OnConnected(std::function<void()> cb);
    void OnDisconnected(std::function<void()> cb);
    void OnNetworkError(std::function<void(const std::string&)> cb);

    // Wire-level traffic for the web log viewer: invoked for every JSON text
    // message received from (incoming=true) or sent to (incoming=false) the
    // server, including the hello handshake. cb may be called from Poll() or
    // from any sender thread; keep it cheap and thread-safe.
    void OnTraffic(std::function<void(bool incoming, const std::string& text)> cb);

    // Must be called periodically (e.g. every 50ms) from the poll thread.
    bool Poll(int timeout_ms = 50);

    // Sends an Opus audio frame using the negotiated protocol version.
    bool SendAudio(std::unique_ptr<AudioStreamPacket> packet);

    bool SendStartListening(ListeningMode mode);
    bool SendStopListening();
    bool SendAbortSpeaking(int reason = 0);
    bool SendWakeWordDetected(const std::string& wake_word);
    // Send text to the server as if it were a recognized utterance. Format:
    // {"type":"listen","state":"detect","text":"..."}. The server runs the
    // normal intent + LLM flow and replies with TTS audio.
    bool SendTextMessage(const std::string& text);
    bool SendMcpMessage(const std::string& message);

private:
    std::string GetHelloMessage() const;
    void ParseServerHello(const cJSON* root);
    void HandleTextMessage(const std::string& text);
    void HandleBinaryMessage(const uint8_t* data, size_t len);
    bool SendText(const std::string& text);
    static void AddTextFontCapabilities(cJSON* root);

    WebSocket ws_;
    // connected_/error_occurred_/handshake_ok_/version_ are read from the
    // encoder thread (SendAudio), HTTP/MCP threads (IsConnected) and written on
    // the poll thread, so they are atomic.
    std::atomic<bool> connected_{false};
    std::atomic<bool> error_occurred_{false};
    std::atomic<bool> handshake_ok_{false};
    std::atomic<int> version_{1};
    // Whether the hello advertises the server-side AEC feature (see
    // SetServerAec). Set on the network thread before Connect, read while
    // building the hello on the same thread; atomic for safety.
    std::atomic<bool> server_aec_{false};
    std::string device_id_;
    std::string client_id_;
    std::string token_;

    int server_sample_rate_ = 16000;
    int server_frame_duration_ = 60;
    mutable std::mutex session_mutex_;
    std::string session_id_;

    std::function<void(std::unique_ptr<AudioStreamPacket>)> on_incoming_audio_;
    std::function<void(const cJSON*)> on_incoming_json_;
    std::function<void()> on_connected_;
    std::function<void()> on_disconnected_;
    std::function<void(const std::string&)> on_network_error_;
    std::function<void(bool, const std::string&)> on_traffic_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_PROTOCOL_H
