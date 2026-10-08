// External-process wake-word engine for the ReSpeaker Core v2 port.
//
// The board's glibc (2.24) is too old to run sherpa-onnx directly, so the
// keyword spotter runs in a separate, fully-static helper executable
// (tools/kws_helper.cc, cross-compiled by respeaker/build_kws_helper.sh).
//
// Transport: an AF_UNIX SOCK_SEQPACKET socketpair (bidirectional, keeps
// message boundaries). PCM frames are sent to the helper as datagrams and wake
// events arrive as datagrams on the same socket. The helper's fd is passed via
// the XZ_KWS_FD environment variable. Logs go to the helper's stderr (which we
// inherit). This avoids mixing a text protocol with stdout.
#include "wake_word.h"

#include <cerrno>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

namespace xzcli {

namespace {

// Largest datagram we send (PCM frames bigger than this are split).
constexpr size_t kMaxMsgBytes = 4096;

class ExternalWakeWord : public WakeWordEngine {
public:
    ~ExternalWakeWord() override { Shutdown(); }

    bool Init(const std::string& model_path, int sample_rate,
              const std::vector<std::string>& keywords) override {
        model_path_ = model_path;
        sample_rate_ = sample_rate;
        std::string helper = FindHelper();
        if (helper.empty()) {
            fprintf(stderr, "[wake] kws_helper not found (set XZ_KWS_HELPER)\n");
            return false;
        }
        std::string kw;
        for (size_t i = 0; i < keywords.size(); i++) {
            if (i) kw += ",";
            kw += keywords[i];
        }
        if (kw.empty()) kw = "你好小智";
        const std::string rate = std::to_string(sample_rate);
        const char* vad = getenv("XZ_VAD_MODEL");
        std::vector<std::string> args = {helper, "--model", model_path_,
                                         "--keywords", kw, "--rate", rate};
        if (vad != nullptr && *vad != '\0') {
            args.push_back("--vad");
            args.push_back(vad);
        }

        int sv[2];
        if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) != 0) {
            fprintf(stderr, "[wake] socketpair failed: %s\n", strerror(errno));
            return false;
        }
        pid_ = fork();
        if (pid_ < 0) {
            close(sv[0]);
            close(sv[1]);
            return false;
        }
        if (pid_ == 0) {
            close(sv[0]);
            char fdstr[16];
            snprintf(fdstr, sizeof(fdstr), "%d", sv[1]);
            setenv("XZ_KWS_FD", fdstr, 1);
            std::vector<char*> argv;
            argv.reserve(args.size() + 1);
            for (auto& s : args) argv.push_back(const_cast<char*>(s.c_str()));
            argv.push_back(nullptr);
            execv(helper.c_str(), argv.data());
            _exit(127);  // exec failed
        }
        close(sv[1]);
        sock_ = sv[0];
        running_.store(true);
        reader_ = std::thread([this] { ReaderLoop(); });
        available_ = true;
        fprintf(stderr, "[wake] external kws_helper: %s (model %s)\n",
                helper.c_str(), model_path_.c_str());
        return true;
    }

    void SetDetectedCallback(DetectedCallback cb) override {
        cb_ = std::move(cb);
    }

    void Feed(const int16_t* data, size_t samples) override {
        if (!available_ || sock_ < 0 || data == nullptr || samples == 0) {
            return;
        }
        static std::atomic<int> calls{0};
        const bool debug = getenv("XZ_KWS_DEBUG") != nullptr;
        const int c = calls.fetch_add(1);
        if (debug && (c % 20) == 0) {
            fprintf(stderr, "[wake] feed %zu samples (call %d)\n", samples, c);
        }
        std::lock_guard<std::mutex> lock(write_mutex_);
        const unsigned char* p = reinterpret_cast<const unsigned char*>(data);
        size_t bytes = samples * sizeof(int16_t);
        size_t off = 0;
        while (off < bytes) {
            const size_t len = std::min(kMaxMsgBytes, bytes - off);
            ssize_t n = send(sock_, p + off, len, MSG_DONTWAIT);
            if (n > 0) {
                off += static_cast<size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EMSGSIZE) {
                // Shouldn't happen (len capped), but drop the frame.
                break;
            }
            // EAGAIN: helper behind; drop the rest of this frame.
            static std::atomic<long> dropped_total{0};
            if (n < 0) {
                const long dropped = static_cast<long>(bytes - off);
                const long total = dropped_total.fetch_add(dropped) + dropped;
                if ((total / 16000) != ((total - dropped) / 16000)) {
                    fprintf(stderr, "[wake] socket backlog: dropped ~%ld s total\n",
                            total / 16000);
                }
            }
            break;
        }
    }

    void Reset() override {}

    bool Available() const override { return available_; }

private:
    std::string FindHelper() {
        const char* env = getenv("XZ_KWS_HELPER");
        if (env != nullptr && *env != '\0') return env;
        char buf[4096];
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) {
            buf[n] = '\0';
            std::string exe(buf);
            size_t slash = exe.rfind('/');
            if (slash != std::string::npos) {
                std::string dir = exe.substr(0, slash);
                std::string p = dir + "/kws_helper";
                if (access(p.c_str(), X_OK) == 0) return p;
                p = dir + "/../bin/kws_helper";
                if (access(p.c_str(), X_OK) == 0) return p;
            }
        }
        if (access("./kws_helper", X_OK) == 0) return "./kws_helper";
        return "";
    }

    void ReaderLoop() {
        char buf[512];
        std::string line;
        while (running_.load()) {
            ssize_t n = recv(sock_, buf, sizeof(buf), 0);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;  // helper closed
            for (ssize_t i = 0; i < n; i++) {
                const char ch = buf[i];
                if (ch == '\n') {
                    if (line.rfind("DETECTED ", 0) == 0) {
                        std::string ww = line.substr(strlen("DETECTED "));
                        fprintf(stderr, "[wake] helper detected: %s\n",
                                ww.c_str());
                        if (cb_) cb_(ww);
                    } else if (!line.empty()) {
                        fprintf(stderr, "[wake] helper: %s\n", line.c_str());
                    }
                    line.clear();
                } else if (line.size() < 256) {
                    line.push_back(ch);
                }
            }
        }
        available_ = false;
    }

    void Shutdown() {
        running_.store(false);
        if (sock_ >= 0) {
            // Wake the reader thread.
            shutdown(sock_, SHUT_RDWR);
            close(sock_);
            sock_ = -1;
        }
        if (reader_.joinable()) reader_.join();
        if (pid_ > 0) {
            int status = 0;
            waitpid(pid_, &status, 0);
            pid_ = -1;
        }
        available_ = false;
    }

    std::string model_path_;
    int sample_rate_ = 16000;
    int sock_ = -1;
    pid_t pid_ = -1;
    std::atomic<bool> running_{false};
    std::atomic<bool> available_{false};
    std::mutex write_mutex_;
    std::thread reader_;
    DetectedCallback cb_;
};

}  // namespace

std::unique_ptr<WakeWordEngine> WakeWordEngine::Create() {
    return std::make_unique<ExternalWakeWord>();
}

}  // namespace xzcli