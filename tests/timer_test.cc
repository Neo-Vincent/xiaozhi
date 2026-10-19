// TimerScheduler unit test: creation, due-pop, daily reschedule, persistence
// load, cancel, and alarm time parsing.
#include <cstdio>
#include <vector>

#include "timer.h"

using namespace xzcli;

namespace {
int failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    } else {
        printf("ok: %s\n", what);
    }
}
}  // namespace

int main() {
    Check(NowEpochMs() > 0, "NowEpochMs returns a wall-clock time");

    const int64_t now = 1000000;  // arbitrary base
    {
        TimerScheduler t;
        int id = t.SetTimer(60, "tea", now);
        Check(id > 0, "SetTimer returns an id");
        Check(t.PopDue(now).empty(), "timer is not due before its time");
        std::vector<TimerInfo> due = t.PopDue(now + 60 * 1000);
        Check(due.size() == 1 && due[0].id == id && due[0].label == "tea",
              "countdown fires once at its due time");
        Check(t.PopDue(now + 120 * 1000).empty(), "one-shot timer is removed after firing");
    }

    {
        TimerScheduler t;
        t.Load({{false, now + 1000, "one"}, {true, now + 1000, "daily"}}, now);
        Check(t.Snapshot().size() == 2, "Load restores both timers");
        std::vector<TimerInfo> due = t.PopDue(now + 2000);
        Check(due.size() == 2, "both timers are due");
        Check(t.Snapshot().size() == 1, "daily alarm is kept, one-shot removed");
        std::vector<TimerInfo> due2 = t.PopDue(now + 2000);
        Check(due2.empty(), "rescheduled daily alarm is not due immediately again");
    }

    {
        // Past one-shots drop; past daily roll forward.
        TimerScheduler t;
        t.Load({{false, now - 5000, "stale"}, {true, now - 5000, "dailypast"}}, now);
        std::vector<PersistedTimer> snap = t.Snapshot();
        Check(snap.size() == 1 && snap[0].label == "dailypast",
              "past one-shot dropped, past daily kept");
        Check(snap[0].fire_at_ms > now, "past daily rolled forward to the future");
    }

    {
        TimerScheduler t;
        int a = t.SetTimer(30, "a", now);
        int b = t.SetTimer(30, "b", now);
        Check(t.Cancel(a), "Cancel removes an existing timer");
        Check(!t.Cancel(9999), "Cancel of an unknown id fails");
        Check(t.CancelAll() == 1, "CancelAll returns the count and empties the list");
        (void)b;
        Check(t.Snapshot().empty(), "no timers remain after CancelAll");
    }

    {
        TimerScheduler t;
        Check(t.SetAlarm("99:99", false, "", now) < 0, "malformed alarm time is rejected");
        Check(t.SetAlarm("07:30", false, "", now) >= 0, "valid alarm time is accepted");
        Check(t.ListJson(now).find("\"alarm\"") != std::string::npos,
              "ListJson reports the type");
    }

    if (failures == 0) {
        printf("ALL TIMER TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", failures);
    return 1;
}
