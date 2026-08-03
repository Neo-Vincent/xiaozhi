#include "http_stream.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <sstream>

namespace xzcli {

namespace {
int ConnectTo(const std::string& host, uint16_t port, int timeout_s) {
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
    int fd = -1;
    for (addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        timeval tv;
        tv.tv_sec = timeout_s;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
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
    std::string current = url;
    for (int redirects = 0; redirects < 8; redirects++) {
        std::string location;
        bool redirect = false;
        if (!OpenOnce(current, location, redirect)) {
            return false;
        }
        if (!redirect) {
            return status_ == 200;
        }
        current = location;
    }
    return false;
}

bool HttpStream::OpenOnce(const std::string& url, std::string& location, bool& redirect) {
    std::string host, path;
    uint16_t port = 80;
    if (!ParseUrl(url, host, path, port)) {
        return false;
    }
    int fd = ConnectTo(host, port, 10);
    if (fd < 0) {
        return false;
    }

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
        fd_ = -1;
        headers_read_ = false;
        return true;
    }
    if (status_ != 200) {
        close(fd);
        return false;
    }
    fd_ = fd;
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
    if (fd_ < 0) {
        return 0;
    }
    ssize_t n = recv(fd_, buf, len, 0);
    if (n < 0) {
        return -1;
    }
    return static_cast<int>(n);
}

void HttpStream::Close() {
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    header_buf_.clear();
    header_pos_ = 0;
    headers_read_ = false;
    body_started_ = false;
    status_ = 0;
    content_length_ = -1;
}

}  // namespace xzcli
