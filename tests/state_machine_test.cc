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
    CHECK(std::string(StateName(DeviceState::kNotConnected)) == "not_connected");
    CHECK(std::string(StateName(DeviceState::kListening)) == "listening");
    CHECK(std::string(StateName(DeviceState::kSpeaking)) == "speaking");
    CHECK(std::string(StateName(DeviceState::kMusic)) == "music");
    CHECK(std::string(StateName(DeviceState::kPrompting)) == "prompting");
    CHECK(std::string(StateName(static_cast<DeviceState>(99))) == "invalid_state");
}

static void TestInitialState() {
    DeviceStateMachine sm;
    // The device boots without a server link, so the initial state is
    // kNotConnected; kIdle is only reached once the connection is up.
    CHECK(sm.GetState() == DeviceState::kNotConnected);
}

// Every state -> same state is a valid no-op and leaves the state unchanged.
static void TestSameStateNoop() {
    DeviceStateMachine sm;
    CHECK(sm.TransitionTo(DeviceState::kNotConnected));
    CHECK(sm.GetState() == DeviceState::kNotConnected);

    // Move to kListening via a legal path (connect, then start), then request
    // it again.
    CHECK(sm.TransitionTo(DeviceState::kIdle));
    CHECK(sm.GetState() == DeviceState::kIdle);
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
    const DeviceState kNotConnectedTo[] = {DeviceState::kIdle, DeviceState::kMusic};
    const DeviceState kIdleTo[] = {DeviceState::kNotConnected, DeviceState::kListening,
                                   DeviceState::kSpeaking, DeviceState::kMusic,
                                   DeviceState::kPrompting};
    const DeviceState kListeningTo[] = {DeviceState::kSpeaking, DeviceState::kMusic,
                                        DeviceState::kIdle, DeviceState::kNotConnected};
    const DeviceState kSpeakingTo[] = {DeviceState::kListening, DeviceState::kMusic,
                                       DeviceState::kIdle, DeviceState::kNotConnected};
    const DeviceState kMusicTo[] = {DeviceState::kNotConnected, DeviceState::kListening,
                                    DeviceState::kSpeaking, DeviceState::kIdle,
                                    DeviceState::kPrompting};
    const DeviceState kPromptingTo[] = {DeviceState::kListening, DeviceState::kIdle,
                                        DeviceState::kNotConnected, DeviceState::kMusic,
                                        DeviceState::kSpeaking};
    const DeviceState* kAll[] = {kNotConnectedTo, kIdleTo, kListeningTo, kSpeakingTo,
                                 kMusicTo, kPromptingTo};
    const int kAllSizes[] = {2, 5, 4, 4, 5, 5};
    const DeviceState kStates[] = {DeviceState::kNotConnected, DeviceState::kIdle,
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
            if (from != DeviceState::kNotConnected) {
                // The machine starts in kNotConnected, so build a legal path to
                // `from` first (kNotConnected -> kIdle is the connect edge, and
                // kIdle -> anything is legal) so the table check is meaningful.
                CHECK(sm.TransitionTo(DeviceState::kIdle));
                if (from != DeviceState::kIdle) {
                    CHECK(sm.TransitionTo(from));
                }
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

// The kMusic -> kNotConnected edge must exist (connection drops while a track
// is playing); kNotConnected -> kMusic is the reconnect landing back on the
// still-playing track. This is the case a first-draft table missed.
static void TestMusicReconnectEdge() {
    DeviceStateMachine sm;
    CHECK(sm.TransitionTo(DeviceState::kMusic));
    CHECK(sm.CanTransitionTo(DeviceState::kNotConnected));
    CHECK(sm.TransitionTo(DeviceState::kNotConnected));
    CHECK(sm.GetState() == DeviceState::kNotConnected);
    CHECK(sm.TransitionTo(DeviceState::kMusic));
    CHECK(sm.GetState() == DeviceState::kMusic);
}

// A music.play / proactive tts:start that races the wake prompt must be able to
// leave kPrompting (a rejected transition there would strand the device in
// "prompting"). Regression guard for the missing kPrompting -> kMusic/kSpeaking
// edges.
static void TestPromptingEdges() {
    DeviceStateMachine sm;
    CHECK(sm.TransitionTo(DeviceState::kIdle));
    CHECK(sm.TransitionTo(DeviceState::kPrompting));
    CHECK(sm.CanTransitionTo(DeviceState::kMusic));
    CHECK(sm.CanTransitionTo(DeviceState::kSpeaking));

    // Take the kMusic edge and confirm it sticks.
    CHECK(sm.TransitionTo(DeviceState::kMusic));
    CHECK(sm.GetState() == DeviceState::kMusic);

    // Fresh prompt -> speaking.
    DeviceStateMachine sm2;
    CHECK(sm2.TransitionTo(DeviceState::kIdle));
    CHECK(sm2.TransitionTo(DeviceState::kPrompting));
    CHECK(sm2.TransitionTo(DeviceState::kSpeaking));
    CHECK(sm2.GetState() == DeviceState::kSpeaking);
}

static void TestListener() {
    DeviceStateMachine sm;
    int calls = 0;
    DeviceState seen_old = DeviceState::kNotConnected;
    DeviceState seen_new = DeviceState::kNotConnected;
    sm.AddStateChangeListener([&](DeviceState old_state, DeviceState new_state) {
        calls++;
        seen_old = old_state;
        seen_new = new_state;
    });
    CHECK(sm.TransitionTo(DeviceState::kIdle));
    CHECK(calls == 1);
    CHECK(seen_old == DeviceState::kNotConnected);
    CHECK(seen_new == DeviceState::kIdle);
    CHECK(sm.TransitionTo(DeviceState::kListening));
    CHECK(calls == 2);
    CHECK(seen_old == DeviceState::kIdle);
    CHECK(seen_new == DeviceState::kListening);
    // Same-state no-op must not notify.
    CHECK(sm.TransitionTo(DeviceState::kListening));
    CHECK(calls == 2);
    // Rejected transition must not notify (kListening -> kPrompting is
    // invalid; kListening -> kNotConnected is legal now, so that would be a
    // poor choice).
    CHECK(!sm.TransitionTo(DeviceState::kPrompting));
    CHECK(calls == 2);
}

int main() {
    TestStateNames();
    TestInitialState();
    TestSameStateNoop();
    TestTransitionTable();
    TestMusicReconnectEdge();
    TestPromptingEdges();
    TestListener();

    if (g_failures == 0) {
        fprintf(stderr, "state_machine_test: all passed\n");
        return 0;
    }
    fprintf(stderr, "state_machine_test: %d failure(s)\n", g_failures);
    return 1;
}
