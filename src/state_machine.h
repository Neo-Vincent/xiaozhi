#ifndef XIAOZHI_CLI_STATE_MACHINE_H
#define XIAOZHI_CLI_STATE_MACHINE_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <vector>

namespace xzcli {

// Device states, aligned with xiaozhi-esp32's device_state.h plus kMusic
// (music playback is a first-class state on the R1's single speaker; it is
// part of a conversation session, see App::EndSession for the rules) and
// kPrompting (a device-side wake prompt like "在的" is playing on the speaker
// before the session actually starts; the mic is not streamed yet).
// kIdle means CONNECTED and not woken; the device is in kNotConnected whenever
// it has not (yet) established the server link (boot, reconnect).
enum class DeviceState : uint8_t {
    kIdle,
    kNotConnected,
    kListening,
    kSpeaking,
    kMusic,
    kPrompting,
};

// Stable state name for logging / the web status page.
const char* StateName(DeviceState s);

// Validated device state machine, mirroring xiaozhi-esp32's DeviceStateMachine
// (main/device_state_machine.cc): every transition is checked against a fixed
// table and invalid ones are rejected with a warning instead of silently
// corrupting the state. The current state is atomic so foreign threads (e.g.
// the audio capture thread) can read it for upload / wake-word gating, but
// ONLY the event-loop thread may call TransitionTo().
class DeviceStateMachine {
public:
    DeviceState GetState() const { return state_.load(); }

    // Whether `from -> to` is legal (same state is always allowed: no-op).
    bool IsValidTransition(DeviceState from, DeviceState to) const;
    bool CanTransitionTo(DeviceState target) const {
        return IsValidTransition(GetState(), target);
    }

    // Attempt a transition. Returns true on success or same-state no-op; false
    // (with a warning logged) for an invalid transition, leaving the state
    // unchanged. Calls registered listeners inline for real changes, so it
    // must be called from the event-loop thread.
    bool TransitionTo(DeviceState new_state);

    using StateListener = std::function<void(DeviceState old_state, DeviceState new_state)>;
    void AddStateChangeListener(StateListener cb);

private:
    void NotifyStateChange(DeviceState old_state, DeviceState new_state);

    std::atomic<DeviceState> state_{DeviceState::kNotConnected};
    std::mutex mutex_;
    std::vector<StateListener> listeners_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_STATE_MACHINE_H
