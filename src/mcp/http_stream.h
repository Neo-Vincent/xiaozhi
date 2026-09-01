#ifndef XIAOZHI_CLI_HTTP_STREAM_H
#define XIAOZHI_CLI_HTTP_STREAM_H

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace xzcli {

// Minimal HTTP/1.1 GET streaming client.
//   - Supports http:// URLs (plaintext).
//   - Follows 302/301 redirects (up to a limit).
//   - Reads body incrementally for streaming decode.
// Used by the media player to pull music from the LAN xiaozhi server.
class HttpStream {
public:
    HttpStream() = default;

    // Open a GET request to `url`. Returns true if a 200 body is ready to
    // read (possibly after following redirects). Connect timeout in seconds.
    bool Open(const std::string& url, int timeout_s = 10);

    // Abort a blocked recv() on the current connection (e.g. from another
    // thread, to unblock the decode thread during shutdown). Idempotent; the
    // next Open()/Close() resets the socket.
    void Shutdown();

    // Read up to `len` bytes into `buf`. Returns bytes read, 0 on EOF,
    // -1 on error.
    int Read(uint8_t* buf, size_t len);

    void Close();

    // HTTP status code of the final response, or 0.
    int status() const { return status_; }
    // Content-Length if known, else -1.
    int64_t content_length() const { return content_length_; }

private:
    bool OpenOnce(const std::string& url, std::string& location, bool& redirect,
                  std::chrono::steady_clock::time_point deadline);
    int fd_ = -1;
    // Guards fd_: Stop() may Shutdown() from another thread while the decode
    // thread reads it in Read()/Close(). Never held across a blocking recv().
    std::mutex fd_mutex_;
    int status_ = 0;
    int64_t content_length_ = -1;
    std::vector<uint8_t> header_buf_;
    bool headers_read_ = false;
    size_t header_pos_ = 0;
    bool body_started_ = false;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_HTTP_STREAM_H
