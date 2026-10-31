#include "uni4mic_capture.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <vector>

#include "log.h"

namespace xzcli {

namespace {
constexpr int kConnectRetries = 10;   // ~2 s at 200 ms
constexpr int kRetryMs = 200;
constexpr int kReconnectMs = 1000;    // backoff while trying to recover
// When true the client also tries to (re)start the helper itself via su (needs
// Magisk root granted to the app). Off by default: the helper is started at
// boot by a Magisk service.d script (no per-app root needed).
constexpr bool kAutoSpawnHelper = false;
}  // namespace

Uni4MicCapture::Uni4MicCapture() = default;

Uni4MicCapture::~Uni4MicCapture() { Stop(); }

bool Uni4MicCapture::Connect() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        connected_ = false;
        return false;
    }
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(port_));
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof(a)) != 0) {
        close(fd);
        connected_ = false;
        return false;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    fd_ = fd;
    connected_ = true;
    return true;
}

bool Uni4MicCapture::SpawnHelper() {
    if (helper_path_.empty()) return false;
    // The helper daemonizes itself, so `su -c '<helper> <port>'` returns once it
    // is listening. Needs Magisk root granted to this app.
    std::string cmd = "su -c '" + helper_path_ + " " + std::to_string(port_) +
                      "' >/dev/null 2>&1";
    XZ_LOGI("[uni4mic] starting helper: %s", cmd.c_str());
    int rc = system(cmd.c_str());
    (void)rc;
    return true;
}

bool Uni4MicCapture::ConnectRef() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in a = {};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(static_cast<uint16_t>(port_ + 1));
    if (connect(fd, reinterpret_cast<struct sockaddr*>(&a), sizeof(a)) != 0) {
        close(fd);
        return false;
    }
    int one = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    ref_fd_ = fd;
    XZ_LOGI("[uni4mic] AEC reference connected on 127.0.0.1:%d", port_ + 1);
    return true;
}

bool Uni4MicCapture::SendReference(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) return false;
    std::lock_guard<std::mutex> lock(ref_mutex_);
    if (ref_fd_ < 0 && !ConnectRef()) {
        return false;
    }
    ref_pending_.insert(ref_pending_.end(), data, data + samples);
    const size_t frame = frame_samples_ > 0 ? frame_samples_ : 960;
    while (ref_pending_.size() >= frame) {
        const size_t bytes = frame * sizeof(int16_t);
        ssize_t w = send(ref_fd_, ref_pending_.data(), bytes, 0);
        if (w != static_cast<ssize_t>(bytes)) {
            close(ref_fd_);
            ref_fd_ = -1;
            ref_pending_.clear();
            return false;
        }
        ref_pending_.erase(ref_pending_.begin(), ref_pending_.begin() + frame);
    }
    return true;
}

bool Uni4MicCapture::Open(int sample_rate, size_t frame_samples, int port,
                          const std::string& helper_path) {
    if (sample_rate != 16000) {
        XZ_LOGE("[uni4mic] only 16000 Hz supported (got %d)", sample_rate);
        return false;
    }
    sample_rate_ = sample_rate;
    frame_samples_ = frame_samples;
    port_ = port;
    helper_path_ = helper_path;

    if (Connect()) {
        opened_ = true;
        XZ_LOGI("[uni4mic] connected to helper on 127.0.0.1:%d (%d Hz mono)", port_,
                sample_rate_);
        return true;
    }
    // Not running (or just died): optionally start it, then retry.
    if (kAutoSpawnHelper) SpawnHelper();
    for (int i = 0; i < kConnectRetries; i++) {
        usleep(kRetryMs * 1000);
        if (Connect()) {
            opened_ = true;
            XZ_LOGI("[uni4mic] helper started; connected on 127.0.0.1:%d", port_);
            return true;
        }
    }
    XZ_LOGE("[uni4mic] helper unreachable on 127.0.0.1:%d (root granted?)", port_);
    return false;
}

void Uni4MicCapture::Start(Callback cb) {
    if (!opened_) return;
    cb_ = std::move(cb);
    pending_.clear();
    running_ = true;
    thread_ = std::thread(&Uni4MicCapture::ThreadMain, this);
}

void Uni4MicCapture::Stop() {
    running_ = false;
    connected_ = false;
    if (fd_ >= 0) {
        shutdown(fd_, SHUT_RDWR);  // unblock the recv() in the thread
    }
    if (thread_.joinable()) thread_.join();
    if (fd_ >= 0) {
        close(fd_);
        fd_ = -1;
    }
    {
        std::lock_guard<std::mutex> lock(ref_mutex_);
        if (ref_fd_ >= 0) {
            close(ref_fd_);
            ref_fd_ = -1;
        }
        ref_pending_.clear();
    }
    opened_ = false;
}

void Uni4MicCapture::Emit(const int16_t* data, size_t samples) {
    pending_.insert(pending_.end(), data, data + samples);
    while (pending_.size() >= frame_samples_) {
        if (cb_) cb_(pending_.data(), frame_samples_);
        pending_.erase(pending_.begin(), pending_.begin() + frame_samples_);
    }
}

void Uni4MicCapture::ThreadMain() {
    std::vector<int16_t> buf(1024);
    while (running_) {
        if (fd_ < 0) {
            // Helper dropped: try to bring it back and reconnect.
            if (!Connect()) {
                if (kAutoSpawnHelper) SpawnHelper();
                for (int i = 0; i < 5 && running_ && !Connect(); i++) {
                    usleep(kRetryMs * 1000);
                }
            }
            if (fd_ < 0) {
                // Still down; keep the loop alive but idle briefly.
                for (int i = 0; i < kReconnectMs / 100 && running_; i++) usleep(100 * 1000);
                continue;
            }
            pending_.clear();
            XZ_LOGI("[uni4mic] reconnected to helper");
        }
        ssize_t n = recv(fd_, buf.data(), buf.size() * sizeof(int16_t), 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            XZ_LOGW("[uni4mic] helper stream ended (%zd); reconnecting", n);
            close(fd_);
            fd_ = -1;
            connected_ = false;
            continue;
        }
        Emit(buf.data(), static_cast<size_t>(n) / sizeof(int16_t));
    }
}

}  // namespace xzcli
