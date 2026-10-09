#include "http_server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <sstream>

namespace xzcli {

namespace {
constexpr size_t kMaxRequestBytes = 256 * 1024;
// Overall per-request deadline: a slow/drip-feed peer must not occupy the
// single HTTP thread for minutes (it is unauthenticated on the LAN).
constexpr int kRequestTimeoutSec = 10;

void SendAll(int fd, const std::string& data) {
    size_t off = 0;
    while (off < data.size()) {
        ssize_t n = send(fd, data.data() + off, data.size() - off, MSG_NOSIGNAL);
        if (n <= 0) {
            return;
        }
        off += static_cast<size_t>(n);
    }
}

std::string StatusText(int code) {
    switch (code) {
        case 200: return "OK";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 400: return "Bad Request";
        case 500: return "Internal Server Error";
        default: return "OK";
    }
}

bool CaseInsensitiveEquals(const std::string& a, const char* b) {
    if (a.size() != std::strlen(b)) {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++) {
        char c = a[i];
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
        if (c != b[i]) {
            return false;
        }
    }
    return true;
}
}  // namespace

std::string UrlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    for (size_t i = 0; i < in.size(); i++) {
        if (in[i] == '%' && i + 2 < in.size()) {
            out += static_cast<char>((hex(in[i + 1]) << 4) | hex(in[i + 2]));
            i += 2;
        } else if (in[i] == '+') {
            out += ' ';
        } else {
            out += in[i];
        }
    }
    return out;
}

std::string HtmlEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 16);
    for (char c : in) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#39;"; break;
            default: out += c;
        }
    }
    return out;
}

HttpServer::HttpServer(int port) : port_(port) {}

HttpServer::~HttpServer() {
    Stop();
}

void HttpServer::OnGet(const std::string& path, HttpHandler handler) {
    get_handlers_[path] = std::move(handler);
}

void HttpServer::OnPost(const std::string& path, HttpHandler handler) {
    post_handlers_[path] = std::move(handler);
}

bool HttpServer::Start() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return false;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(static_cast<uint16_t>(port_));
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
        perror("http bind");
        close(fd);
        return false;
    }
    if (listen(fd, 8) < 0) {
        perror("http listen");
        close(fd);
        return false;
    }
    // Publish the fd before the listen thread starts so it observes a valid
    // value, and use atomic exchange in Stop() to avoid a data race with the
    // accept() loop.
    listen_fd_.store(fd);
    running_ = true;
    thread_ = std::thread(&HttpServer::ListenLoop, this);
    return true;
}

void HttpServer::Stop() {
    running_ = false;
    const int fd = listen_fd_.exchange(-1);
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
    if (thread_.joinable()) {
        thread_.join();
    }
}

void HttpServer::ListenLoop() {
    while (running_) {
        const int listen_fd = listen_fd_.load();
        if (listen_fd < 0) {
            break;
        }
        sockaddr_in peer;
        socklen_t peer_len = sizeof(peer);
        int fd = accept(listen_fd, reinterpret_cast<sockaddr*>(&peer), &peer_len);
        if (fd < 0) {
            if (!running_) {
                break;
            }
            continue;
        }
        HandleClient(fd);
        close(fd);
    }
}

void HttpServer::HandleClient(int fd) {
    using clock = std::chrono::steady_clock;
    try {
        // Read request headers + body. Simple bounded read.
        const auto deadline = clock::now() + std::chrono::seconds(kRequestTimeoutSec);
        std::string raw;
        char buf[4096];
        ssize_t n;
        // A client that never reads its response must not block the single
        // HTTP thread forever (send() has no bounded default); and one that
        // drip-feeds the request must be cut off by the overall deadline.
        struct timeval tv;
        tv.tv_sec = 5;
        tv.tv_usec = 0;
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

        bool got_headers = false;
        bool body_incomplete = false;
        long content_length = 0;
        while ((n = recv(fd, buf, sizeof(buf), 0)) > 0) {
            if (clock::now() >= deadline) {
                break;
            }
            raw.append(buf, static_cast<size_t>(n));
            if (!got_headers) {
                size_t hdr_end = raw.find("\r\n\r\n");
                if (hdr_end != std::string::npos) {
                    // Parse Content-Length (case-insensitive).
                    std::string headers = raw.substr(0, hdr_end);
                    std::istringstream hdr_ss(headers);
                    std::string line;
                    while (std::getline(hdr_ss, line)) {
                        size_t colon = line.find(':');
                        if (colon == std::string::npos) {
                            continue;
                        }
                        if (CaseInsensitiveEquals(line.substr(0, colon), "content-length")) {
                            content_length = std::atol(line.substr(colon + 1).c_str());
                        }
                    }
                    got_headers = true;
                }
            }
            if (got_headers) {
                size_t body_start = raw.find("\r\n\r\n") + 4;
                if (raw.size() - body_start >= static_cast<size_t>(content_length)) {
                    break;
                }
            }
            if (raw.size() > kMaxRequestBytes) {
                break;
            }
        }
        if (got_headers) {
            size_t body_start = raw.find("\r\n\r\n") + 4;
            if (raw.size() - body_start < static_cast<size_t>(content_length)) {
                // Timeout or 64KB cap cut the body short: treat the request as
                // malformed instead of parsing a truncated payload (which would
                // e.g. silently save half of a POST /config form).
                body_incomplete = true;
            }
        }

        // Parse request line.
        size_t line_end = raw.find("\r\n");
        std::string request_line = (line_end == std::string::npos) ? raw : raw.substr(0, line_end);
        std::istringstream line_ss(request_line);
        std::string method, path;
        line_ss >> method >> path;

        HttpRequest req;
        req.method = method;
        size_t qmark = path.find('?');
        if (qmark != std::string::npos) {
            req.query = path.substr(qmark + 1);
            req.path = path.substr(0, qmark);
        } else {
            req.path = path;
        }

        // Extract body.
        size_t body_start = raw.find("\r\n\r\n");
        if (body_start != std::string::npos) {
            req.body = raw.substr(body_start + 4);
        }
        // Parse form (application/x-www-form-urlencoded).
        if (!req.body.empty()) {
            std::istringstream body_ss(req.body);
            std::string field;
            while (std::getline(body_ss, field, '&')) {
                size_t eq = field.find('=');
                if (eq == std::string::npos) {
                    req.form[UrlDecode(field)] = "";
                } else {
                    req.form[UrlDecode(field.substr(0, eq))] = UrlDecode(field.substr(eq + 1));
                }
            }
        }

        HttpResponse res;
        if (raw.empty() || body_incomplete || content_length < 0 ||
            content_length > static_cast<long>(kMaxRequestBytes)) {
            // Never hand a truncated/oversized request to a handler: it would
            // be recorded as a legitimate save (ok:true) with the tail missing.
            res.status = 400;
            res.body = "Bad Request";
        } else {
            const auto* handlers = (method == "GET") ? &get_handlers_
                                  : (method == "POST") ? &post_handlers_ : nullptr;
            if (handlers == nullptr) {
                res.status = 405;
                res.body = "Method Not Allowed";
            } else {
                auto it = handlers->find(req.path);
                if (it != handlers->end()) {
                    it->second(req, res);
                } else {
                    res.status = 404;
                    res.body = "Not Found";
                }
            }
        }

        std::ostringstream resp;
        resp << "HTTP/1.1 " << res.status << " " << StatusText(res.status) << "\r\n"
             << "Content-Type: " << res.content_type << "\r\n"
             << "Content-Length: " << res.body.size() << "\r\n"
             << "Connection: close\r\n"
             << "\r\n"
             << res.body;
        SendAll(fd, resp.str());
    } catch (const std::exception& e) {
        // A handler or allocation failure must never kill the whole process via
        // std::terminate (this server is unauthenticated on the LAN).
        fprintf(stderr, "[http] request handler exception: %s\n", e.what());
        SendAll(fd, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 21\r\n"
                    "Connection: close\r\n\r\nInternal Server Error");
    } catch (...) {
        fprintf(stderr, "[http] unknown request handler exception\n");
        SendAll(fd, "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 21\r\n"
                    "Connection: close\r\n\r\nInternal Server Error");
    }
}

}  // namespace xzcli
