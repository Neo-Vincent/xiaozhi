#include "http_stream.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <sstream>

namespace xzcli {

namespace {
int64_t RemainingMs(std::chrono::steady_clock::time_point deadline) {
    const auto now = std::chrono::steady_clock::now();
    if (now >= deadline) {
        return 0;
    }
    return std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count();
}

// Blocking connect() has no timeout (a black-hole IP stalls for ~2 minutes per
// address) and this runs on the event loop (music.play) unless async: connect
// with poll(), bounded by `timeout_ms` overall across the address list.
int ConnectTo(const std::string& host, uint16_t port, int timeout_ms) {
    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", port);
    if (getaddrinfo(host.c_str(), port_str, &hints, &res) != 0) {
        return -1;
    }
    if (timeout_ms <= 0) {
        timeout_ms = 5000;
    }
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    int fd = -1;
    bool connected = false;
    for (addrinfo* ai = res; ai != nullptr && !connected; ai = ai->ai_next) {
        if (RemainingMs(deadline) <= 0) {
            break;
        }
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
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
        const int64_t remain = RemainingMs(deadline);
        if (remain <= 0) {
            close(fd);
            fd = -1;
            break;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLOUT;
        const int pr = poll(&pfd, 1, static_cast<int>(remain));
        if (pr <= 0) {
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
    if (!connected && fd >= 0) {
        close(fd);
        fd = -1;
    }
    return fd;
}

bool ParseUrl(const std::string& url, std::string& host, std::string& path, uint16_t& port) {
    if (url.rfind("http://", 0) != 0) {
        return false;
    }
    std::string rest = url.substr(7);
    size_t slash = rest.find('/');
    std::string hostport;
    if (slash == std::string::npos) {
        hostport = rest;
        path = "/";
    } else {
        hostport = rest.substr(0, slash);
        path = rest.substr(slash);
    }
    port = 80;
    size_t colon = hostport.rfind(':');
    if (colon != std::string::npos) {
        port = static_cast<uint16_t>(std::atoi(hostport.substr(colon + 1).c_str()));
        hostport = hostport.substr(0, colon);
    }
    host = hostport;
    return !host.empty();
}
}  // namespace

bool HttpStream::Open(const std::string& url, int timeout_s) {
    Close();
    // Enforce a TOTAL time budget across every redirect hop: without it, 8
    // redirects x (connect + one header round-trip) could each eat a full
    // timeout and stall the caller (event loop / MCP worker) for minutes.
    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(timeout_s > 0 ? timeout_s : 10);
    std::string current = url;
    for (int redirects = 0; redirects < 8; redirects++) {
        if (RemainingMs(deadline) <= 0) {
            return false;
        }
        std::string location;
        bool redirect = false;
        if (!OpenOnce(current, location, redirect, deadline)) {
            return false;
        }
        if (!redirect) {
            return status_ == 200;
        }
        current = location;
    }
    return false;
}

bool HttpStream::OpenOnce(const std::string& url, std::string& location, bool& redirect,
                          std::chrono::steady_clock::time_point deadline) {
    std::string host, path;
    uint16_t port = 80;
    if (!ParseUrl(url, host, path, port)) {
        return false;
    }
    int fd = ConnectTo(host, port, static_cast<int>(RemainingMs(deadline)));
    if (fd < 0) {
        return false;
    }

    // Bound the header read by what is left of the overall budget.
    struct timeval tv;
    tv.tv_sec = 5;
    tv.tv_usec = 0;
    const int64_t remain = RemainingMs(deadline);
    if (remain > 0 && remain < 5000) {
        tv.tv_sec = static_cast<long>(remain / 1000);
        tv.tv_usec = static_cast<long>((remain % 1000) * 1000);
    }
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    std::ostringstream req;
    req << "GET " << path << " HTTP/1.1\r\n"
        << "Host: " << host << "\r\n"
        << "User-Agent: xiaozhi-cli/1.0\r\n"
        << "Accept: */*\r\n"
        << "Connection: close\r\n\r\n";
    std::string req_str = req.str();
    if (send(fd, req_str.data(), req_str.size(), MSG_NOSIGNAL) < 0) {
        close(fd);
        return false;
    }

    // Read status line + headers.
    header_buf_.clear();
    header_pos_ = 0;
    char buf[2048];
    ssize_t n;
    std::string headers;
    while (headers.find("\r\n\r\n") == std::string::npos) {
        if (RemainingMs(deadline) <= 0) {
            close(fd);
            return false;
        }
        n = recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) {
            close(fd);
            return false;
        }
        headers.append(buf, static_cast<size_t>(n));
        if (headers.size() > 65536) {
            close(fd);
            return false;
        }
    }
    size_t header_end = headers.find("\r\n\r\n");
    std::string head = headers.substr(0, header_end);
    header_buf_.assign(headers.begin() + header_end + 4, headers.end());
    body_started_ = !header_buf_.empty();
    headers_read_ = true;

    // Status line.
    size_t sp1 = head.find(' ');
    status_ = 0;
    if (sp1 != std::string::npos) {
        status_ = std::atoi(head.c_str() + sp1 + 1);
    }

    // Headers.
    content_length_ = -1;
    std::istringstream hs(head);
    std::string line;
    while (std::getline(hs, line)) {
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string key = line.substr(0, colon);
        std::string val = line.substr(colon + 1);
        while (!val.empty() && (val[0] == ' ' || val[0] == '\r')) val.erase(0, 1);
        if (key == "Content-Length") {
            content_length_ = std::atoll(val.c_str());
        } else if (key == "Location") {
            location = val;
        }
    }

    if (status_ == 301 || status_ == 302 || status_ == 303 || status_ == 307) {
        redirect = !location.empty();
        close(fd);
        {
            std::lock_guard<std::mutex> lock(fd_mutex_);
            fd_ = -1;
        }
        headers_read_ = false;
        return true;
    }
    if (status_ != 200) {
        close(fd);
        return false;
    }
    {
        // No decode thread is alive yet (Play() opens before spawning it), but
        // keep the write under the guard so Close()/Shutdown() can never race.
        std::lock_guard<std::mutex> lock(fd_mutex_);
        fd_ = fd;
    }
    return true;
}

int HttpStream::Read(uint8_t* buf, size_t len) {
    // First serve any buffered header remainder.
    if (header_pos_ < header_buf_.size()) {
        size_t avail = header_buf_.size() - header_pos_;
        size_t take = avail < len ? avail : len;
        memcpy(buf, header_buf_.data() + header_pos_, take);
        header_pos_ += take;
        return static_cast<int>(take);
    }
    int fd;
    {
        std::lock_guard<std::mutex> lock(fd_mutex_);
        fd = fd_;
    }
    if (fd < 0) {
        return 0;
    }
    // recv() runs unlocked: it may block (bounded by SO_RCVTIMEO) and must not
    // hold the mutex that Shutdown()/Close() need to abort it.
    ssize_t n = recv(fd, buf, len, 0);
    if (n < 0) {
        return -1;
    }
    return static_cast<int>(n);
}

void HttpStream::Shutdown() {
    int fd;
    {
        std::lock_guard<std::mutex> lock(fd_mutex_);
        fd = fd_;
    }
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
    }
}

void HttpStream::Close() {
    int fd;
    {
        std::lock_guard<std::mutex> lock(fd_mutex_);
        fd = fd_;
        fd_ = -1;
    }
    if (fd >= 0) {
        close(fd);
    }
    header_buf_.clear();
    header_pos_ = 0;
    headers_read_ = false;
    body_started_ = false;
    status_ = 0;
    content_length_ = -1;
}

}  // namespace xzcli
