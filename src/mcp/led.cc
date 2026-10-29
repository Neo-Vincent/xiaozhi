#include "led.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>

#include "log.h"

namespace xzcli {

const char* LedSceneName(LedScene s) {
    switch (s) {
        case LedScene::kOff: return "off";
        case LedScene::kIdle: return "idle";
        case LedScene::kNotConnected: return "not_connected";
        case LedScene::kListening: return "listening";
        case LedScene::kSpeaking: return "speaking";
        case LedScene::kMusic: return "music";
        case LedScene::kPrompting: return "prompting";
    }
    return "unknown";
}

float PcmRmsLevel01(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) {
        return 0.0f;
    }
    double sum = 0.0;
    for (size_t i = 0; i < samples; i++) {
        double v = static_cast<double>(data[i]);
        sum += v * v;
    }
    double level = std::sqrt(sum / static_cast<double>(samples)) / 32768.0;
    if (level < 0.0) level = 0.0;
    if (level > 1.0) level = 1.0;
    return static_cast<float>(level);
}

namespace {

constexpr const char* kLedPath = "/sys/class/leds/multi_leds0/led_color";
constexpr int kFrameMs = 30;  // breathing frame interval
// The led_driver root daemon (tools/led_driver) that owns the sysfs write when
// SELinux blocks the app domain from touching the node directly.
constexpr int kLedDriverPort = 17482;
constexpr const char* kLedDriverAddr = "127.0.0.1";

// Per-scene behavior: base color + breathing envelope. The driver renders a
// static color whose magnitude is the brightness, so breathing = writing a
// smooth sequence of scaled colors. min_pct/max_pct are percents of the base
// color (0 = off). For level-driven scenes max_pct is the ceiling and the
// actual peak follows ILedController::SetLevel().
struct SceneParams {
    int r, g, b;
    int min_pct;
    int max_pct;
    bool level_driven;
    int period_ms;
};

const SceneParams& ParamsFor(LedScene s) {
    // Colors chosen to be night-friendly (no bright blue on standby) and to
    // read clearly as the assistant's status.
    static const SceneParams kIdle = {0xFF, 0xB8, 0x78, 3, 5, false, 3000};
    static const SceneParams kNotConnected = {0xFF, 0x4D, 0x4D, 8, 40, false, 3000};
    static const SceneParams kListening = {0x00, 0xFF, 0x66, 5, 100, true, 2500};
    static const SceneParams kSpeaking = {0x00, 0xD5, 0xFF, 8, 100, true, 2500};
    static const SceneParams kMusic = {0xB2, 0x4B, 0xFF, 8, 100, true, 3000};
    static const SceneParams kPrompting = {0xFF, 0xFF, 0xFF, 15, 70, false, 1800};
    switch (s) {
        case LedScene::kIdle: return kIdle;
        case LedScene::kNotConnected: return kNotConnected;
        case LedScene::kListening: return kListening;
        case LedScene::kSpeaking: return kSpeaking;
        case LedScene::kMusic: return kMusic;
        case LedScene::kPrompting: return kPrompting;
        default: return kIdle;
    }
}

}  // namespace

class SysfsLedController : public ILedController {
public:
    SysfsLedController() {
        int fd = ::open(kLedPath, O_WRONLY | O_CLOEXEC);
        if (fd >= 0) {
            ::close(fd);
            available_ = true;
        } else {
            // SELinux (Enforcing) forbids the app domain from writing the
            // sysfs node even though it is 0666. Fall back to the led_driver
            // root daemon over a loopback socket (no root in the app).
            if (ConnectDriver()) {
                available_ = true;
                use_driver_ = true;
                XZ_LOGI("[led] sysfs write blocked; using led_driver daemon");
            } else {
                available_ = false;
                XZ_LOGW("[led] no %s and no led_driver (LED not available)", kLedPath);
            }
        }
        if (available_) {
            thread_ = std::thread(&SysfsLedController::Run, this);
        }
    }

    ~SysfsLedController() override { Shutdown(); }

    bool Available() const override { return available_.load(); }

    bool SetEnabled(bool enabled) override {
        if (!available_.load()) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        enabled_ = enabled;
        RefreshTargetLocked();
        return true;
    }

    bool Enabled() const override { return enabled_.load(); }

    bool ApplyScene(LedScene scene) override {
        if (!available_.load()) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        scene_ = scene;
        auto_ = true;
        RefreshTargetLocked();
        return true;
    }

    void SetLevel(float level01) override {
        if (!available_.load()) return;
        if (level01 < 0.0f) level01 = 0.0f;
        if (level01 > 1.0f) level01 = 1.0f;
        level_.store(level01);
    }

    bool SetManual(uint32_t rgb, int brightness_pct) override {
        if (!available_.load()) return false;
        if (brightness_pct < 0) brightness_pct = 0;
        if (brightness_pct > 100) brightness_pct = 100;
        std::lock_guard<std::mutex> lock(mutex_);
        auto_ = false;
        manual_rgb_ = rgb;
        manual_pct_ = brightness_pct;
        RefreshTargetLocked();
        return true;
    }

    bool SetAuto() override {
        if (!available_.load()) return false;
        std::lock_guard<std::mutex> lock(mutex_);
        auto_ = true;
        RefreshTargetLocked();
        return true;
    }

    uint32_t ManualRgb() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return manual_rgb_;
    }

    int ManualBrightness() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return manual_pct_;
    }

    bool Auto() const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return auto_;
    }

    std::string StatusJson(LedScene current_scene) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!available_.load()) {
            return "{\"available\":false}";
        }
        int r, g, b, peak;
        if (auto_) {
            const SceneParams& p = ParamsFor(scene_);
            r = p.r;
            g = p.g;
            b = p.b;
            peak = p.level_driven ? 100 : p.max_pct;
        } else {
            r = (manual_rgb_ >> 16) & 0xFF;
            g = (manual_rgb_ >> 8) & 0xFF;
            b = manual_rgb_ & 0xFF;
            peak = manual_pct_;
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "{\"available\":true,\"enabled\":%s,\"mode\":\"%s\",\"scene\":\"%s\","
                      "\"color\":\"%02X%02X%02X\",\"brightness\":%d}",
                      enabled_ ? "true" : "false", auto_ ? "auto" : "manual",
                      LedSceneName(current_scene), r, g, b, peak);
        return buf;
    }

    void Shutdown() override {
        if (!thread_.joinable()) return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            running_ = false;
        }
        thread_.join();
        WriteSysfs(0, 0, 0);
        if (driver_fd_ >= 0) {
            ::close(driver_fd_);
            driver_fd_ = -1;
        }
    }

private:
    // Recompute the output target (color + breathing envelope) from the current
    // enabled/auto/scene/manual state. Caller must hold mutex_.
    void RefreshTargetLocked() {
        if (!enabled_) {
            target_off_ = true;
        } else if (auto_) {
            target_off_ = false;
            scene_params_ = ParamsFor(scene_);
        } else {
            target_off_ = (manual_rgb_ == 0) || (manual_pct_ <= 0);
            SceneParams p;
            p.r = (manual_rgb_ >> 16) & 0xFF;
            p.g = (manual_rgb_ >> 8) & 0xFF;
            p.b = manual_rgb_ & 0xFF;
            p.level_driven = false;
            p.period_ms = 3000;
            if (target_off_) {
                p.min_pct = 0;
                p.max_pct = 0;
            } else {
                p.min_pct = manual_pct_ / 8;
                if (p.min_pct < 1) p.min_pct = 1;
                p.max_pct = manual_pct_;
            }
            scene_params_ = p;
        }
        force_write_ = true;  // reflect the new target immediately
    }

    void Run() {
        int phase = 0;
        int last_r = -1, last_g = -1, last_b = -1;
        float level_smooth = 0.0f;
        while (true) {
            int r, g, b;
            bool write_it = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (!running_) break;
                if (target_off_) {
                    r = g = b = 0;
                    phase = 0;
                } else {
                    const SceneParams& p = scene_params_;
                    int peak_pct = p.max_pct;
                    if (p.level_driven) {
                        // Smooth the real-time level: fast attack, slow release,
                        // so the light responds to speech but does not flicker.
                        float target = level_.load();
                        float k = (target >= level_smooth) ? 0.35f : 0.10f;
                        level_smooth += k * (target - level_smooth);
                        peak_pct = p.min_pct + static_cast<int>(
                            (p.max_pct - p.min_pct) * level_smooth + 0.5f);
                    }
                    const double frac =
                        0.5 * (1.0 - std::cos(2.0 * 3.14159265358979323846 * phase / p.period_ms));
                    int pct = p.min_pct + static_cast<int>((peak_pct - p.min_pct) * frac + 0.5);
                    r = p.r * pct / 100;
                    g = p.g * pct / 100;
                    b = p.b * pct / 100;
                    phase += kFrameMs;
                    if (phase >= p.period_ms) phase = 0;
                }
                if (force_write_ || r != last_r || g != last_g || b != last_b) {
                    force_write_ = false;
                    last_r = r;
                    last_g = g;
                    last_b = b;
                    write_it = true;
                }
            }
            if (write_it) {
                WriteSysfs(r, g, b);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(kFrameMs));
        }
    }

    void WriteSysfs(int r, int g, int b) {
        if (use_driver_) {
            SendDriver(r, g, b);
            return;
        }
        char buf[12];
        int n = std::snprintf(buf, sizeof(buf), "7fff %02x%02x%02x", r & 0xFF, g & 0xFF, b & 0xFF);
        int fd = ::open(kLedPath, O_WRONLY | O_CLOEXEC);
        if (fd < 0) {
            if (!warned_.exchange(true)) XZ_LOGE("[led] open %s failed", kLedPath);
            return;
        }
        ssize_t w = ::write(fd, buf, static_cast<size_t>(n));
        ::close(fd);
        if (w != n && !warned_.exchange(true)) {
            XZ_LOGE("[led] write %s failed (%zd/%d)", kLedPath, w, n);
        }
    }

    // Send one frame to the led_driver daemon (the payload plus newline). The
    // socket is reconnected lazily if the daemon is restarted.
    void SendDriver(int r, int g, int b) {
        char buf[13];
        int n = std::snprintf(buf, sizeof(buf), "7fff %02x%02x%02x\n", r & 0xFF, g & 0xFF, b & 0xFF);
        if (driver_fd_ < 0 && !ConnectDriver()) {
            if (!warned_.exchange(true)) XZ_LOGE("[led] no led_driver connection");
            return;
        }
        ssize_t w = ::send(driver_fd_, buf, static_cast<size_t>(n), MSG_NOSIGNAL);
        if (w != n) {
            ::close(driver_fd_);
            driver_fd_ = -1;
            if (!warned_.exchange(true)) XZ_LOGE("[led] led_driver send failed; reconnecting");
        }
    }

    bool ConnectDriver() {
        int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) return false;
        sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kLedDriverPort);
        ::inet_pton(AF_INET, kLedDriverAddr, &addr.sin_addr);
        if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0) {
            ::close(fd);
            return false;
        }
        driver_fd_ = fd;
        return true;
    }

    std::atomic<bool> available_{true};
    std::atomic<bool> enabled_{true};
    std::atomic<float> level_{0.0f};
    mutable std::mutex mutex_;
    bool running_ = true;
    bool auto_ = true;
    bool target_off_ = false;
    bool force_write_ = true;
    bool use_driver_ = false;
    int driver_fd_ = -1;
    LedScene scene_ = LedScene::kIdle;
    SceneParams scene_params_ = ParamsFor(LedScene::kIdle);
    uint32_t manual_rgb_ = 0xFFFFFF;
    int manual_pct_ = 50;
    std::atomic<bool> warned_{false};
    std::thread thread_;
};

std::unique_ptr<ILedController> CreateLedController() {
    return std::make_unique<SysfsLedController>();
}

}  // namespace xzcli
