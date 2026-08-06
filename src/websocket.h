#ifndef XIAOZHI_CLI_WEBSOCKET_H
#define XIAOZHI_CLI_WEBSOCKET_H

#include <string>
#include <vector>
#include <functional>
#include <memory>
#include <mutex>

namespace xzcli {

// Minimal RFC6455 WebSocket client over OpenSSL (wss) or plain TCP (ws).
// Poll() must be called from one thread; frames are delivered via callbacks.
// Send* functions are safe to call from any thread: SendFrame serializes all
// writers on send_mutex_ (the app sends audio from the encoder thread, JSON
// from the poll thread, and MCP notifications from the media decode thread).
class WebSocket {
public:
    using MessageCallback = std::function<void(const uint8_t* data, size_t len, bool binary)>;
    using CloseCallback = std::function<void()>;

    WebSocket();
    ~WebSocket();

    WebSocket(const WebSocket&) = delete;
    WebSocket& operator=(const WebSocket&) = delete;

    // Connect to ws:// or wss:// URL. Returns true on successful handshake.
    bool Connect(const std::string& url, int timeout_ms = 10000);

    void SetHeader(const std::string& key, const std::string& value);

    void OnMessage(MessageCallback cb) { on_message_ = std::move(cb); }
    void OnClose(CloseCallback cb) { on_close_ = std::move(cb); }

    bool IsConnected() const { return connected_; }

    // Send text (fin=true). Returns false on failure.
    bool SendText(const std::string& text);
    // Send binary message.
    bool SendBinary(const uint8_t* data, size_t len);
    bool SendBinary(const std::vector<uint8_t>& data);
    // Send a WebSocket Ping frame (RFC6455 keepalive). Server replies Pong.
    bool SendPing();

    // Process pending socket activity. Blocks up to timeout_ms. Returns false
    // if the connection was closed/errored.
    bool Poll(int timeout_ms = 100);

    void Close();

    // Last error string (for diagnostics).
    const std::string& last_error() const { return last_error_; }

private:
    enum class Opcode : uint8_t {
        kContinuation = 0x0,
        kText = 0x1,
        kBinary = 0x2,
        kClose = 0x8,
        kPing = 0x9,
        kPong = 0xA,
    };

    struct Frame {
        Opcode opcode;
        bool fin;
        uint8_t mask_key[4];
        std::vector<uint8_t> payload;
    };

    bool ParseUrl(const std::string& url, bool& use_tls, std::string& host,
                  std::string& path, uint16_t& port);
    bool DoHandshake(const std::string& host, const std::string& path, bool use_tls);
    bool RecvFrame(Frame& frame);
    bool ReadFrameHeader(uint8_t* b0, uint8_t* b1, uint64_t& payload_len);
    bool SendFrame(Opcode opcode, const uint8_t* data, size_t len);
    bool ReadBytes(uint8_t* dst, size_t len, int timeout_ms);
    bool WriteAll(const uint8_t* data, size_t len);
    void HandleIncoming(const Frame& frame);
    static std::string Base64Encode(const uint8_t* data, size_t len);
    static std::string Sha1Base64(const std::string& input);

    int fd_ = -1;
    void* ssl_ = nullptr;          // SSL*
    void* ssl_ctx_ = nullptr;      // SSL_CTX*
    bool connected_ = false;
    bool use_tls_ = false;
    std::string last_error_;
    std::vector<std::pair<std::string, std::string>> extra_headers_;

    std::string host_for_connect_;
    std::string path_;
    uint16_t port_ = 0;
    uint64_t frame_payload_len_ = 0;

    // Fragmented message reassembly.
    bool fragmented_ = false;
    Opcode fragmented_opcode_ = Opcode::kBinary;
    std::vector<uint8_t> fragmented_buffer_;

    MessageCallback on_message_;
    CloseCallback on_close_;

    // Serializes SendText/SendBinary/SendFrame writers across threads.
    std::mutex send_mutex_;

    // Keepalive state (see Poll): timestamps of the last frame written to and
    // read from the socket, and whether a ping is awaiting its pong.
    int64_t last_send_ms_ = 0;
    int64_t last_recv_ms_ = 0;
    bool ping_outstanding_ = false;
    int64_t ping_sent_ms_ = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_WEBSOCKET_H
