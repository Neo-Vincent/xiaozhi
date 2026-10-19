#include "timer.h"

#include <algorithm>
#include <cstdio>
#include <ctime>

#include "cJSON.h"

namespace xzcli {

namespace {
constexpr int64_t kDayMs = 24LL * 60 * 60 * 1000;

// Parse "HH:MM" (also tolerates "H:MM"). Returns false on malformed input or an
// out-of-range time.
bool ParseHhMm(const std::string& s, int* hour, int* minute) {
    int h = 0, m = 0;
    char extra = 0;
    if (std::sscanf(s.c_str(), "%d:%d%c", &h, &m, &extra) != 2) {
        return false;
    }
    if (h < 0 || h > 23 || m < 0 || m > 59) {
        return false;
    }
    *hour = h;
    *minute = m;
    return true;
}

// Epoch ms of the next local occurrence of hour:minute at/after now_ms.
int64_t NextOccurrenceMs(int64_t now_ms, int hour, int minute) {
    std::time_t now_s = static_cast<std::time_t>(now_ms / 1000);
    std::tm tm;
    localtime_r(&now_s, &tm);
    tm.tm_hour = hour;
    tm.tm_min = minute;
    tm.tm_sec = 0;
    std::time_t fire = std::mktime(&tm);
    int64_t fire_ms = static_cast<int64_t>(fire) * 1000;
    if (fire_ms <= now_ms) {
        fire_ms += kDayMs;
    }
    return fire_ms;
}
}  // namespace

int64_t NowEpochMs() {
    return static_cast<int64_t>(std::time(nullptr)) * 1000;
}

void TimerScheduler::Load(const std::vector<PersistedTimer>& persisted, int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    timers_.clear();
    next_id_ = 1;
    for (const auto& p : persisted) {
        TimerInfo t;
        t.id = next_id_++;
        t.daily = p.daily;
        t.alarm = true;
        t.fire_at_ms = p.fire_at_ms;
        t.label = p.label;
        if (t.fire_at_ms <= now_ms) {
            if (!t.daily) {
                continue;  // a one-shot whose time passed while off: drop it
            }
            while (t.fire_at_ms <= now_ms) {
                t.fire_at_ms += kDayMs;
            }
        }
        timers_.push_back(t);
    }
}

std::vector<PersistedTimer> TimerScheduler::Snapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<PersistedTimer> out;
    out.reserve(timers_.size());
    for (const auto& t : timers_) {
        PersistedTimer p;
        p.daily = t.daily;
        p.fire_at_ms = t.fire_at_ms;
        p.label = t.label;
        out.push_back(p);
    }
    return out;
}

int TimerScheduler::SetTimer(int duration_s, const std::string& label, int64_t now_ms) {
    if (duration_s < 1) {
        duration_s = 1;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    TimerInfo t;
    t.id = next_id_++;
    t.alarm = false;
    t.daily = false;
    t.fire_at_ms = now_ms + static_cast<int64_t>(duration_s) * 1000;
    t.label = label;
    timers_.push_back(t);
    return t.id;
}

int TimerScheduler::SetAlarm(const std::string& hhmm, bool daily, const std::string& label,
                             int64_t now_ms) {
    int h = 0, m = 0;
    if (!ParseHhMm(hhmm, &h, &m)) {
        return -1;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    TimerInfo t;
    t.id = next_id_++;
    t.alarm = true;
    t.daily = daily;
    t.fire_at_ms = NextOccurrenceMs(now_ms, h, m);
    t.label = label;
    timers_.push_back(t);
    return t.id;
}

bool TimerScheduler::Cancel(int id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(timers_.begin(), timers_.end(),
                           [id](const TimerInfo& t) { return t.id == id; });
    if (it == timers_.end()) {
        return false;
    }
    timers_.erase(it);
    return true;
}

int TimerScheduler::CancelAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    int n = static_cast<int>(timers_.size());
    timers_.clear();
    return n;
}

std::string TimerScheduler::ListJson(int64_t now_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    cJSON* arr = cJSON_CreateArray();
    for (const auto& t : timers_) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddNumberToObject(o, "id", t.id);
        cJSON_AddStringToObject(o, "type", t.alarm ? "alarm" : "timer");
        cJSON_AddBoolToObject(o, "daily", t.daily);
        cJSON_AddNumberToObject(o, "fire_at_ms", static_cast<double>(t.fire_at_ms));
        int64_t remaining = t.fire_at_ms - now_ms;
        if (remaining < 0) remaining = 0;
        cJSON_AddNumberToObject(o, "remaining_s", static_cast<double>(remaining / 1000));
        cJSON_AddStringToObject(o, "label", t.label.c_str());
        cJSON_AddItemToArray(arr, o);
    }
    char* str = cJSON_PrintUnformatted(arr);
    std::string out = str ? str : "[]";
    if (str) cJSON_free(str);
    cJSON_Delete(arr);
    return out;
}

std::vector<TimerInfo> TimerScheduler::PopDue(int64_t now_ms) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<TimerInfo> due;
    auto it = timers_.begin();
    while (it != timers_.end()) {
        if (it->fire_at_ms > now_ms) {
            ++it;
            continue;
        }
        if (it->daily) {
            due.push_back(*it);
            while (it->fire_at_ms <= now_ms) {
                it->fire_at_ms += kDayMs;
            }
            ++it;
        } else {
            due.push_back(*it);
            it = timers_.erase(it);
        }
    }
    return due;
}

}  // namespace xzcli
