#include "websocket.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <cstdio>
#include <sstream>

namespace xzcli {

namespace {
const char* kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

// Send a WS Ping this often when no other traffic has gone out. Long idle
// stretches (kIdle, or music playback) otherwise let NAT/LB/proxy idle timeouts
// or a half-dead peer silently drop the connection.
constexpr int64_t kPingIntervalMs = 30 * 1000;

// If a ping goes unanswered for this long the connection is assumed dead and
// closed so the caller reconnects promptly (RFC6455: peers MUST answer ping
// with pong; all websocket servers do).
constexpr int64_t kPongTimeoutMs = 10 * 1000;

// Once Poll() has seen the socket readable, a frame's header and payload may
// still arrive in several TCP segments (large MCP/tool JSON frames are
// especially prone to this). Wait briefly for the rest instead of treating a
// short read as a dead connection.
constexpr int kFrameReadTimeoutMs = 1000;

int64_t NowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

// Blocking connect() has no timeout (a black-hole IP stalls ~2 minutes per
// address) and the caller (the event loop's reconnect path) cannot afford that.
// Connect with poll(), bounded by an overall deadline across all resolved
// addresses, so Connect(url, timeout_ms) actually honors its timeout.
int OpenTcpSocket(const std::string& host, uint16_t port, int timeout_ms, std::string& err) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo* res = nullptr;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", port);
    int rc = getaddrinfo(host.c_str(), port_str, &hints, &res);
    if (rc != 0) {
        err = "getaddrinfo: " + std::string(gai_strerror(rc));
        return -1;
    }

    if (timeout_ms <= 0) {
        timeout_ms = 5000;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

    int fd = -1;
    bool connected = false;
    for (struct addrinfo* ai = res; ai != nullptr && !connected; ai = ai->ai_next) {
        const auto before = std::chrono::steady_clock::now();
        if (before >= deadline) {
            break;
        }
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) {
            continue;
        }
        const int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        const int cret = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (cret == 0) {
            connected = true;
            fcntl(fd, F_SETFL, flags);
            break;
        }
        if (errno != EINPROGRESS && errno != EWOULDBLOCK) {
            close(fd);
            fd = -1;
            continue;
        }
        const auto remain_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   deadline - before)
                                   .count();
        if (remain_ms <= 0) {
            close(fd);
            fd = -1;
            break;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int pr = poll(&pfd, 1, static_cast<int>(remain_ms));
        if (pr <= 0) {
            if (pr == 0) {
                err = "tcp connect timeout";
            }
            close(fd);
            fd = -1;
            continue;
        }
        int soerr = 0;
        socklen_t slen = sizeof(soerr);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen);
        if (soerr != 0) {
            close(fd);
            fd = -1;
            continue;
        }
        connected = true;
        fcntl(fd, F_SETFL, flags);
    }
    freeaddrinfo(res);
    if (fd < 0 && err.empty()) {
        err = "connect failed";
    }
    if (fd >= 0 && connected) {
        // Restore bounded I/O for the connection phase that follows (does not
        // affect connect()).
        struct timeval tv;
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    }
    return fd;
}

}  // namespace

WebSocket::WebSocket() = default;

WebSocket::~WebSocket() {
    Close();
}

bool WebSocket::ParseUrl(const std::string& url, bool& use_tls, std::string& host,
                         std::string& path, uint16_t& port) {
    use_tls = false;
    port = 80;
    std::string rest = url;

    if (rest.rfind("wss://", 0) == 0) {
        use_tls = true;
        port = 443;
        rest = rest.substr(6);
    } else if (rest.rfind("ws://", 0) == 0) {
        rest = rest.substr(5);
    } else {
        last_error_ = "unsupported URL scheme: " + url;
        return false;
    }

    size_t slash = rest.find('/');
    if (slash == std::string::npos) {
        host = rest;
        path = "/";
    } else {
        host = rest.substr(0, slash);
        path = rest.substr(slash);
    }

    size_t colon = host.rfind(':');
    if (colon != std::string::npos) {
        std::string port_str = host.substr(colon + 1);
        if (!port_str.empty() && std::all_of(port_str.begin(), port_str.end(),
                                             [](char c) { return c >= '0' && c <= '9'; })) {
            port = static_cast<uint16_t>(std::atoi(port_str.c_str()));
            host = host.substr(0, colon);
        }
    }
    return true;
}

void WebSocket::SetHeader(const std::string& key, const std::string& value) {
    for (auto& h : extra_headers_) {
        if (h.first == key) {
            h.second = value;
            return;
        }
    }
    extra_headers_.emplace_back(key, value);
}

bool WebSocket::WriteAll(const uint8_t* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        if (use_tls_) {
            int n = SSL_write(static_cast<SSL*>(ssl_), data + off, static_cast<int>(len - off));
            if (n <= 0) {
                int err = SSL_get_error(static_cast<SSL*>(ssl_), n);
                if (err == SSL_ERROR_WANT_WRITE || err == SSL_ERROR_WANT_READ) {
                    continue;
                }
                last_error_ = "SSL_write failed";
                return false;
            }
            off += static_cast<size_t>(n);
        } else {
            ssize_t n = send(fd_, data + off, len - off, MSG_NOSIGNAL);
            if (n <= 0) {
                last_error_ = "send failed";
                return false;
            }
            off += static_cast<size_t>(n);
        }
    }
    return true;
}

bool WebSocket::ReadBytes(uint8_t* dst, size_t len, int timeout_ms) {
    size_t got = 0;
    while (got < len) {
        if (use_tls_) {
            int n = SSL_read(static_cast<SSL*>(ssl_), dst + got, static_cast<int>(len - got));
            if (n > 0) {
                got += static_cast<size_t>(n);
                continue;
            }
            int err = SSL_get_error(static_cast<SSL*>(ssl_), n);
            if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
                if (timeout_ms <= 0) {
                    continue;
                }
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(fd_, &rfds);
                struct timeval tv;
                tv.tv_sec = timeout_ms / 1000;
                tv.tv_usec = (timeout_ms % 1000) * 1000;
                int rc = select(fd_ + 1, &rfds, nullptr, nullptr, &tv);
                if (rc <= 0) {
                    last_error_ = "select timeout in SSL_read";
                    return false;
                }
                timeout_ms = 0;
                continue;
            }
            last_error_ = "SSL_read failed";
            return false;
        } else {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(fd_, &rfds);
            struct timeval tv;
            tv.tv_sec = timeout_ms / 1000;
            tv.tv_usec = (timeout_ms % 1000) * 1000;
            int rc = select(fd_ + 1, &rfds, nullptr, nullptr, &tv);
            if (rc <= 0) {
                last_error_ = "read timeout";
                return false;
            }
            ssize_t n = recv(fd_, dst + got, len - got, 0);
            if (n <= 0) {
                last_error_ = "recv failed/closed";
                return false;
            }
            got += static_cast<size_t>(n);
        }
    }
    return true;
}

std::string WebSocket::Base64Encode(const uint8_t* data, size_t len) {
    static const char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t n = data[i] << 16;
        if (i + 1 < len) n |= data[i + 1] << 8;
        if (i + 2 < len) n |= data[i + 2];
        out += tbl[(n >> 18) & 0x3F];
        out += tbl[(n >> 12) & 0x3F];
        out += (i + 1 < len) ? tbl[(n >> 6) & 0x3F] : '=';
        out += (i + 2 < len) ? tbl[n & 0x3F] : '=';
    }
    return out;
}

std::string WebSocket::Sha1Base64(const std::string& input) {
    unsigned char digest[SHA_DIGEST_LENGTH];
    SHA1(reinterpret_cast<const unsigned char*>(input.data()), input.size(), digest);
    return Base64Encode(digest, SHA_DIGEST_LENGTH);
}

bool WebSocket::DoHandshake(const std::string& host, const std::string& path, bool use_tls) {
    std::ostringstream req;
    req << "GET " << path << " HTTP/1.1\r\n"
        << "Host: " << host << "\r\n"
        << "Upgrade: websocket\r\n"
        << "Connection: Upgrade\r\n"
        << "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
        << "Sec-WebSocket-Version: 13\r\n";
    for (const auto& h : extra_headers_) {
        req << h.first << ": " << h.second << "\r\n";
    }
    req << "\r\n";

    std::string req_str = req.str();
    if (!WriteAll(reinterpret_cast<const uint8_t*>(req_str.data()), req_str.size())) {
        return false;
    }

    // Read status line + headers.
    std::string response;
    while (response.find("\r\n\r\n") == std::string::npos) {
        uint8_t c;
        if (!ReadBytes(&c, 1, 5000)) {
            last_error_ = "handshake read failed: " + last_error_;
            return false;
        }
        response += static_cast<char>(c);
        if (response.size() > 8192) {
            last_error_ = "handshake response too large";
            return false;
        }
    }

    // Validate status code.
    size_t sp1 = response.find(' ');
    size_t sp2 = response.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        last_error_ = "malformed handshake status line";
        return false;
    }
    std::string status = response.substr(sp1 + 1, sp2 - sp1 - 1);
    if (status != "101") {
        last_error_ = "handshake rejected, status=" + status;
        return false;
    }

    // Validate Sec-WebSocket-Accept.
    std::string expected = Sha1Base64("dGhlIHNhbXBsZSBub25jZQ==" + std::string(kGuid));
    size_t accept_pos = response.find("Sec-WebSocket-Accept:");
    if (accept_pos == std::string::npos) {
        last_error_ = "missing Sec-WebSocket-Accept";
        return false;
    }
    size_t line_end = response.find("\r\n", accept_pos);
    std::string accept_line =
        response.substr(accept_pos + 21, line_end - accept_pos - 21);
    // Trim whitespace.
    size_t ws = accept_line.find_first_not_of(" \t");
    if (ws != std::string::npos) {
        accept_line = accept_line.substr(ws);
    }
    size_t we = accept_line.find_last_not_of(" \t\r\n");
    if (we != std::string::npos) {
        accept_line = accept_line.substr(0, we + 1);
    }
    if (accept_line != expected) {
        last_error_ = "Sec-WebSocket-Accept mismatch";
        return false;
    }
    return true;
}

bool WebSocket::Connect(const std::string& url, int timeout_ms) {
    last_error_.clear();  // don't accumulate across reconnect attempts
    Close();

    if (!ParseUrl(url, use_tls_, host_for_connect_, path_, port_)) {
        return false;
    }

    fd_ = OpenTcpSocket(host_for_connect_, port_, timeout_ms, last_error_);
    if (fd_ < 0) {
        last_error_ = "tcp connect: " + last_error_;
        return false;
    }

    if (use_tls_) {
#if OPENSSL_VERSION_NUMBER < 0x10100000L
        // OpenSSL 1.0.x (Android 5.1 system libssl): SSLv23_client_method is
        // the "any version" client method; set the max/min via options.
        ssl_ctx_ = SSL_CTX_new(SSLv23_client_method());
#else
        ssl_ctx_ = SSL_CTX_new(TLS_client_method());
#endif
        if (ssl_ctx_ == nullptr) {
            last_error_ = "SSL_CTX_new failed";
            Close();
            return false;
        }
#if OPENSSL_VERSION_NUMBER >= 0x10100000L
        SSL_CTX_set_min_proto_version(static_cast<SSL_CTX*>(ssl_ctx_), TLS1_2_VERSION);
#endif
        ssl_ = SSL_new(static_cast<SSL_CTX*>(ssl_ctx_));
        if (ssl_ == nullptr) {
            last_error_ = "SSL_new failed";
            Close();
            return false;
        }
        SSL_set_fd(static_cast<SSL*>(ssl_), fd_);
        // SNI (required for wss:// virtual hosts).
        SSL_set_tlsext_host_name(static_cast<SSL*>(ssl_), host_for_connect_.c_str());
        // Do not verify server cert by default; the token authenticates the client.
        SSL_set_verify(static_cast<SSL*>(ssl_), SSL_VERIFY_NONE, nullptr);
        if (SSL_connect(static_cast<SSL*>(ssl_)) != 1) {
            last_error_ = "TLS handshake failed";
            Close();
            return false;
        }
    }

    if (!DoHandshake(host_for_connect_, path_, use_tls_)) {
        Close();
        return false;
    }

    connected_ = true;
    last_send_ms_ = NowMs();
    last_recv_ms_ = NowMs();
    ping_outstanding_ = false;
    return true;
}

bool WebSocket::SendText(const std::string& text) {
    return SendFrame(Opcode::kText, reinterpret_cast<const uint8_t*>(text.data()), text.size());
}

bool WebSocket::SendBinary(const uint8_t* data, size_t len) {
    return SendFrame(Opcode::kBinary, data, len);
}

bool WebSocket::SendBinary(const std::vector<uint8_t>& data) {
    return SendBinary(data.data(), data.size());
}

bool WebSocket::SendPing() {
    return SendFrame(Opcode::kPing, nullptr, 0);
}

bool WebSocket::SendFrame(Opcode opcode, const uint8_t* data, size_t len) {
    std::lock_guard<std::mutex> lock(send_mutex_);
    if (!connected_) {
        last_error_ = "not connected";
        return false;
    }

    uint8_t header[10];
    size_t hdr_len = 2;
    header[0] = static_cast<uint8_t>(0x80 | static_cast<uint8_t>(opcode));
    header[1] = 0x80;  // masked, client-to-server must be masked
    if (len < 126) {
        header[1] |= static_cast<uint8_t>(len);
    } else if (len <= 0xFFFF) {
        header[1] |= 126;
        header[2] = static_cast<uint8_t>((len >> 8) & 0xFF);
        header[3] = static_cast<uint8_t>(len & 0xFF);
        hdr_len = 4;
    } else {
        header[1] |= 127;
        uint64_t len64 = len;
        for (int i = 0; i < 8; i++) {
            header[2 + i] = static_cast<uint8_t>((len64 >> (56 - 8 * i)) & 0xFF);
        }
        hdr_len = 10;
    }

    uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};
    std::vector<uint8_t> masked(len);
    for (size_t i = 0; i < len; i++) {
        masked[i] = data[i] ^ mask[i & 3];
    }

    if (!WriteAll(header, hdr_len)) {
        return false;
    }
    if (!WriteAll(mask, 4)) {
        return false;
    }
    if (!WriteAll(masked.data(), masked.size())) {
        return false;
    }
    last_send_ms_ = NowMs();
    return true;
}

bool WebSocket::ReadFrameHeader(uint8_t* b0, uint8_t* b1, uint64_t& payload_len) {
    if (!ReadBytes(b0, 1, kFrameReadTimeoutMs)) return false;
    if (!ReadBytes(b1, 1, kFrameReadTimeoutMs)) return false;

    payload_len = (*b1) & 0x7F;
    if (payload_len == 126) {
        uint8_t ext[2];
        if (!ReadBytes(ext, 2, kFrameReadTimeoutMs)) return false;
        payload_len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    } else if (payload_len == 127) {
        uint8_t ext[8];
        if (!ReadBytes(ext, 8, kFrameReadTimeoutMs)) return false;
        payload_len = 0;
        for (int i = 0; i < 8; i++) {
            payload_len = (payload_len << 8) | ext[i];
        }
    }
    return true;
}

bool WebSocket::RecvFrame(Frame& frame) {
    uint8_t b0, b1;
    if (!ReadFrameHeader(&b0, &b1, frame_payload_len_)) {
        return false;
    }

    frame.fin = (b0 & 0x80) != 0;
    frame.opcode = static_cast<Opcode>(b0 & 0x0F);

    if (frame_payload_len_ > 16 * 1024 * 1024) {
        last_error_ = "frame too large";
        return false;
    }

    // Server frames are not masked per spec.
    frame.payload.resize(frame_payload_len_);
    if (frame_payload_len_ > 0 &&
        !ReadBytes(frame.payload.data(), frame_payload_len_, kFrameReadTimeoutMs)) {
        return false;
    }
    last_recv_ms_ = NowMs();
    return true;
}

bool WebSocket::Poll(int timeout_ms) {
    if (!connected_) {
        return false;
    }

    // Keepalive: the connection can sit quiet for long stretches (idle, or
    // during music playback) and be silently killed by NAT/LB/proxy idle
    // timeouts or a half-dead peer. Send a WS Ping before that can happen, and
    // treat an unanswered ping as a dead connection so we reconnect promptly.
    const int64_t now = NowMs();
    if (now - last_send_ms_ >= kPingIntervalMs) {
        if (!SendFrame(Opcode::kPing, nullptr, 0)) {
            Close();
            return false;
        }
        if (!ping_outstanding_) {
            ping_outstanding_ = true;
            ping_sent_ms_ = now;
        }
    }
    // Liveness check: once a ping is outstanding, any received frame (a pong
    // or otherwise) proves the peer is alive. Missing it means a dead link.
    if (ping_outstanding_) {
        if (last_recv_ms_ > ping_sent_ms_) {
            ping_outstanding_ = false;
        } else if (now - ping_sent_ms_ >= kPongTimeoutMs) {
            last_error_ = "ping timeout (no pong within " + std::to_string(kPongTimeoutMs) +
                          "ms)";
            fprintf(stderr, "[ws] %s; closing\n", last_error_.c_str());
            Close();
            return false;
        }
    }

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(fd_, &rfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    int rc = select(fd_ + 1, &rfds, nullptr, nullptr, &tv);
    if (rc == 0) {
        return true;  // timeout, still connected
    }
    if (rc < 0) {
        return true;
    }

    if (use_tls_ && SSL_pending(static_cast<SSL*>(ssl_)) <= 0) {
        // In TLS mode we must also check whether the underlying socket has data
        // that SSL hasn't buffered yet. select already said readable.
    }

    // Try to read frames until the buffer is drained or we hit a blocking state.
    for (int guard = 0; guard < 64; guard++) {
        // Check if more data is available.
        fd_set tmp;
        FD_ZERO(&tmp);
        FD_SET(fd_, &tmp);
        struct timeval ztv = {0, 0};
        rc = select(fd_ + 1, &tmp, nullptr, nullptr, &ztv);
        if (rc <= 0) {
            break;
        }

        Frame frame;
        if (!RecvFrame(frame)) {
            fprintf(stderr, "[ws] recv failed: %s\n", last_error_.c_str());
            Close();
            return false;
        }
        HandleIncoming(frame);
        if (!connected_) {
            return false;
        }
    }
    return true;
}

void WebSocket::HandleIncoming(const Frame& frame) {
    switch (frame.opcode) {
        case Opcode::kPing:
            SendFrame(Opcode::kPong, frame.payload.data(), frame.payload.size());
            break;
        case Opcode::kPong:
            break;
        case Opcode::kClose:
            Close();
            break;
        case Opcode::kText:
        case Opcode::kBinary:
            if (frame.fin) {
                if (fragmented_) {
                    // Should not happen with our simple server assumptions.
                    fragmented_ = false;
                }
                if (on_message_) {
                    on_message_(frame.payload.data(), frame.payload.size(),
                                frame.opcode == Opcode::kBinary);
                }
            } else {
                fragmented_ = true;
                fragmented_opcode_ = frame.opcode;
                fragmented_buffer_.assign(frame.payload.begin(), frame.payload.end());
            }
            break;
        case Opcode::kContinuation:
            if (!fragmented_) {
                last_error_ = "unexpected continuation frame";
                Close();
                break;
            }
            fragmented_buffer_.insert(fragmented_buffer_.end(), frame.payload.begin(),
                                      frame.payload.end());
            if (frame.fin) {
                Opcode op = fragmented_opcode_;
                std::vector<uint8_t> full = std::move(fragmented_buffer_);
                fragmented_ = false;
                if (on_message_) {
                    on_message_(full.data(), full.size(), op == Opcode::kBinary);
                }
            }
            break;
    }
}

void WebSocket::Close() {
    if (connected_ && fd_ >= 0) {
        // Send a close frame, best effort.
        uint8_t close_payload[2] = {0x03, 0xE8};
        SendFrame(Opcode::kClose, close_payload, sizeof(close_payload));
    }
    connected_ = false;
    if (ssl_ != nullptr) {
        SSL_free(static_cast<SSL*>(ssl_));
        ssl_ = nullptr;
    }
    if (ssl_ctx_ != nullptr) {
        SSL_CTX_free(static_cast<SSL_CTX*>(ssl_ctx_));
        ssl_ctx_ = nullptr;
    }
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    fragmented_ = false;
    fragmented_buffer_.clear();
    last_send_ms_ = 0;
    last_recv_ms_ = 0;
    ping_outstanding_ = false;
    if (on_close_) {
        on_close_();
    }
}

}  // namespace xzcli
