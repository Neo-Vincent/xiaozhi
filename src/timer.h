#ifndef XIAOZHI_CLI_TIMER_H
#define XIAOZHI_CLI_TIMER_H

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "config.h"

namespace xzcli {

// A scheduled timer/alarm.
struct TimerInfo {
    int id = 0;
    bool alarm = false;      // true = absolute time-of-day alarm, false = countdown
    bool daily = false;      // repeats at the same wall-clock time
    int64_t fire_at_ms = 0;  // epoch milliseconds (wall clock)
    std::string label;
};

// Device-side timer/alarm store, shared by the self.timer.* MCP tools and the
// app's event loop (which polls PopDue and rings). Thread-safe; times are
// absolute wall-clock epoch ms so a persisted timer survives a reboot.
class TimerScheduler {
public:
    // Restore persisted timers at startup. Past one-shot entries are dropped;
    // past daily entries roll forward to their next occurrence.
    void Load(const std::vector<PersistedTimer>& persisted, int64_t now_ms);

    // Current timers for persistence.
    std::vector<PersistedTimer> Snapshot() const;

    // Create a one-shot countdown timer of `duration_s` seconds. Returns the id.
    int SetTimer(int duration_s, const std::string& label, int64_t now_ms);

    // Create an alarm at local "HH:MM" (24h). `daily` repeats each day. Returns
    // the id, or -1 on malformed time.
    int SetAlarm(const std::string& hhmm, bool daily, const std::string& label,
                 int64_t now_ms);

    bool Cancel(int id);
    int CancelAll();

    // JSON array for self.timer.list.
    std::string ListJson(int64_t now_ms) const;

    // Remove and return the timers due at now_ms. Due daily entries are
    // rescheduled to their next occurrence (and kept).
    std::vector<TimerInfo> PopDue(int64_t now_ms);

private:
    mutable std::mutex mutex_;
    std::vector<TimerInfo> timers_;
    int next_id_ = 1;
};

// Wall-clock epoch milliseconds (used for alarms; distinct from the app's
// monotonic NowMs helper).
int64_t NowEpochMs();

}  // namespace xzcli

#endif  // XIAOZHI_CLI_TIMER_H
