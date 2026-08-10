#include "key_monitor.h"

#include <cstdio>
#include <cstring>

#include "cJSON.h"

namespace xzcli {

// Name a scancode on the R1's rk29-keypad (event0, Generic.kl layout).
// These are the physical buttons of interest; the app also records every other
// key so stray codes are visible too.
static const char* ScanCodeName(int scan) {
    switch (scan) {
        case 195: return "PHICOMM_OK";
        case 143: return "WAKEUP";
        case 116: return "POWER";
        case 139: return "MENU";
        case 158: return "BACK";
        case 114: return "VOLUME_DOWN";
        case 115: return "VOLUME_UP";
        default: return "";
    }
}

KeyMonitor::KeyMonitor() = default;
KeyMonitor::~KeyMonitor() = default;

void KeyMonitor::Report(int key_code, int scan_code, int action, int64_t time_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.push_back({key_code, scan_code, action, time_ms});
    if (events_.size() > 64) {
        events_.pop_front();
    }
    last_time_ms_ = time_ms;
    if (action == 1) {  // ACTION_DOWN
        ++total_;
        if (scan_code == 195) ++ok_down_;
        if (scan_code == 143) ++wake_down_;
    }
    if (scan_code == 195) ok_last_action_ = action;
    if (scan_code == 143) wake_last_action_ = action;
}

std::string KeyMonitor::StatusJson() const {
    std::lock_guard<std::mutex> lock(mutex_);
    cJSON* root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "available", true);
    cJSON_AddNumberToObject(root, "total", total_);
    cJSON_AddNumberToObject(root, "ok_down", ok_down_);
    cJSON_AddNumberToObject(root, "wake_down", wake_down_);
    cJSON_AddNumberToObject(root, "last_time_ms", last_time_ms_);

    cJSON* recent = cJSON_CreateArray();
    for (const auto& ev : events_) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "key_code", ev.key_code);
        cJSON_AddNumberToObject(item, "scan_code", ev.scan_code);
        const char* name = ScanCodeName(ev.scan_code);
        if (name[0] != '\0') {
            cJSON_AddStringToObject(item, "name", name);
        }
        const char* action = "up";
        if (ev.action == 1) action = "down";
        else if (ev.action == 2) action = "repeat";
        cJSON_AddStringToObject(item, "action", action);
        cJSON_AddNumberToObject(item, "time_ms", ev.time_ms);
        cJSON_AddItemToArray(recent, item);
    }
    cJSON_AddItemToObject(root, "recent", recent);

    char* str = cJSON_PrintUnformatted(root);
    std::string out = str ? str : "{}";
    if (str) cJSON_free(str);
    cJSON_Delete(root);
    return out;
}

void KeyMonitor::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    events_.clear();
    total_ = 0;
    ok_down_ = 0;
    wake_down_ = 0;
    ok_last_action_ = -1;
    wake_last_action_ = -1;
}

}  // namespace xzcli
