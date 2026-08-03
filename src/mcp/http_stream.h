#ifndef XIAOZHI_CLI_HTTP_STREAM_H
#define XIAOZHI_CLI_HTTP_STREAM_H

#include <cstdint>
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

    // Read up to `len` bytes into `buf`. Returns bytes read, 0 on EOF,
    // -1 on error.
    int Read(uint8_t* buf, size_t len);

    void Close();

    // HTTP status code of the final response, or 0.
    int status() const { return status_; }
    // Content-Length if known, else -1.
    int64_t content_length() const { return content_length_; }

private:
    bool OpenOnce(const std::string& url, std::string& location, bool& redirect);
    int fd_ = -1;
    int status_ = 0;
    int64_t content_length_ = -1;
    std::vector<uint8_t> header_buf_;
    bool headers_read_ = false;
    size_t header_pos_ = 0;
    bool body_started_ = false;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_HTTP_STREAM_H
