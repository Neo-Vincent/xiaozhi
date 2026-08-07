// Unit tests for the validated device state machine (src/state_machine.cc).
#include <cassert>
#include <cstdio>
#include <string>

#include "state_machine.h"

using namespace xzcli;

static int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                  \
        }                                                                  \
    } while (0)

static void TestStateNames() {
    CHECK(std::string(StateName(DeviceState::kIdle)) == "idle");
    CHECK(std::string(StateName(DeviceState::kConnecting)) == "connecting");
    CHECK(std::string(StateName(DeviceState::kListening)) == "listening");
    CHECK(std::string(StateName(DeviceState::kSpeaking)) == "speaking");
    CHECK(std::string(StateName(DeviceState::kMusic)) == "music");
    CHECK(std::string(StateName(DeviceState::kPrompting)) == "prompting");
    CHECK(std::string(StateName(static_cast<DeviceState>(99))) == "invalid_state");
}

static void TestInitialState() {
    DeviceStateMachine sm;
    CHECK(sm.GetState() == DeviceState::kIdle);
}

// Every state -> same state is a valid no-op and leaves the state unchanged.
static void TestSameStateNoop() {
    DeviceStateMachine sm;
    CHECK(sm.TransitionTo(DeviceState::kIdle));
    CHECK(sm.GetState() == DeviceState::kIdle);

    // Move to kListening via a legal path, then request it again.
    CHECK(sm.TransitionTo(DeviceState::kListening));
    CHECK(sm.GetState() == DeviceState::kListening);
    CHECK(sm.TransitionTo(DeviceState::kListening));
    CHECK(sm.GetState() == DeviceState::kListening);
}

// The transition table derived from the real App::SetState() call sites.
// Exhaustively verify: allowed transitions pass and actually change state,
// disallowed ones are rejected and leave the state unchanged.
static void TestTransitionTable() {
    // from -> allowed-to sets (the same-state case is checked separately).
    const DeviceState kIdleTo[] = {DeviceState::kConnecting, DeviceState::kListening,
                                   DeviceState::kSpeaking, DeviceState::kMusic,
                                   DeviceState::kPrompting};
    const DeviceState kConnectingTo[] = {DeviceState::kIdle, DeviceState::kListening,
                                         DeviceState::kMusic};
    const DeviceState kListeningTo[] = {DeviceState::kSpeaking, DeviceState::kMusic,
                                        DeviceState::kIdle};
    const DeviceState kSpeakingTo[] = {DeviceState::kListening, DeviceState::kMusic,
                                       DeviceState::kIdle};
    const DeviceState kMusicTo[] = {DeviceState::kConnecting, DeviceState::kListening,
                                    DeviceState::kSpeaking, DeviceState::kIdle,
                                    DeviceState::kPrompting};
    const DeviceState kPromptingTo[] = {DeviceState::kListening, DeviceState::kIdle,
                                        DeviceState::kConnecting};
    const DeviceState* kAll[] = {kIdleTo, kConnectingTo, kListeningTo, kSpeakingTo,
                                 kMusicTo, kPromptingTo};
    const int kAllSizes[] = {5, 3, 3, 3, 5, 3};
    const DeviceState kStates[] = {DeviceState::kIdle, DeviceState::kConnecting,
                                   DeviceState::kListening, DeviceState::kSpeaking,
                                   DeviceState::kMusic, DeviceState::kPrompting};

    for (int fi = 0; fi < 6; fi++) {
        DeviceState from = kStates[fi];
        for (int ti = 0; ti < 6; ti++) {
            DeviceState to = kStates[ti];
            // Same-state is always a valid no-op; otherwise consult the table.
            bool allowed = (from == to);
            for (int a = 0; a < kAllSizes[fi] && !allowed; a++) {
                if (kAll[fi][a] == to) allowed = true;
            }
            DeviceStateMachine sm;
            if (from != DeviceState::kIdle) {
                // Move to `from` first via a legal chain so the table check is
                // meaningful (idle is the machine's initial state).
                CHECK(sm.TransitionTo(from));
            }
            CHECK(sm.IsValidTransition(from, to) == allowed);
            bool ok = sm.TransitionTo(to);
            if (allowed) {
                CHECK(ok);
                CHECK(sm.GetState() == to);
            } else {
                CHECK(!ok);
                CHECK(sm.GetState() == from);  // rejected, unchanged
            }
        }
    }
}

// The kMusic -> kConnecting edge must exist (reconnect while a track is
// playing), the case a first-draft table missed.
static void TestMusicReconnectEdge() {
    DeviceStateMachine sm;
    CHECK(sm.TransitionTo(DeviceState::kMusic));
    CHECK(sm.CanTransitionTo(DeviceState::kConnecting));
    CHECK(sm.TransitionTo(DeviceState::kConnecting));
    CHECK(sm.GetState() == DeviceState::kConnecting);
    CHECK(sm.TransitionTo(DeviceState::kMusic));
    CHECK(sm.GetState() == DeviceState::kMusic);
}

static void TestListener() {
    DeviceStateMachine sm;
    int calls = 0;
    DeviceState seen_old = DeviceState::kIdle;
    DeviceState seen_new = DeviceState::kIdle;
    sm.AddStateChangeListener([&](DeviceState old_state, DeviceState new_state) {
        calls++;
        seen_old = old_state;
        seen_new = new_state;
    });
    CHECK(sm.TransitionTo(DeviceState::kListening));
    CHECK(calls == 1);
    CHECK(seen_old == DeviceState::kIdle);
    CHECK(seen_new == DeviceState::kListening);
    // Same-state no-op must not notify.
    CHECK(sm.TransitionTo(DeviceState::kListening));
    CHECK(calls == 1);
    // Rejected transition must not notify (kListening -> kConnecting is
    // invalid; kListening -> kMusic is legal, so that would be a poor choice).
    CHECK(!sm.TransitionTo(DeviceState::kConnecting));
    CHECK(calls == 1);
}

int main() {
    TestStateNames();
    TestInitialState();
    TestSameStateNoop();
    TestTransitionTable();
    TestMusicReconnectEdge();
    TestListener();

    if (g_failures == 0) {
        fprintf(stderr, "state_machine_test: all passed\n");
        return 0;
    }
    fprintf(stderr, "state_machine_test: %d failure(s)\n", g_failures);
    return 1;
}
