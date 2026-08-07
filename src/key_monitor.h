#ifndef XIAOZHI_CLI_KEY_MONITOR_H
#define XIAOZHI_CLI_KEY_MONITOR_H

#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

namespace xzcli {

// Records key events reported from the app's foreground activity (the
// framework KeyEvent path, which requires window focus and works without root).
// Served to the web status page (/api/status -> keys) so a button press can be
// seen live on the device.
class KeyMonitor {
public:
    KeyMonitor();
    ~KeyMonitor();

    // Record a key event. action: 0 = up, 1 = down, 2 = repeat.
    void Report(int key_code, int scan_code, int action, int64_t time_ms);

    // JSON for /api/status "keys" field.
    std::string StatusJson() const;

    void Clear();

private:
    struct KeyEvent {
        int key_code;
        int scan_code;
        int action;
        int64_t time_ms;
    };

    mutable std::mutex mutex_;
    std::deque<KeyEvent> events_;
    int64_t last_time_ms_ = 0;
    int total_ = 0;
    int ok_down_ = 0;   // KEYCODE_PHICOMM_OK downs
    int wake_down_ = 0; // KEYCODE_WAKEUP downs
    int ok_last_action_ = -1;
    int wake_last_action_ = -1;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_KEY_MONITOR_H
