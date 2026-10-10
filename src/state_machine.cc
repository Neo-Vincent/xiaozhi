#include "state_machine.h"

#include <cstdio>
#include <utility>

namespace xzcli {

static const char* const STATE_NAMES[] = {
    "idle", "not_connected", "listening", "speaking", "music", "prompting",
    "invalid_state",
};

const char* StateName(DeviceState s) {
    const int i = static_cast<int>(s);
    if (i >= 0 && i <= static_cast<int>(DeviceState::kPrompting)) {
        return STATE_NAMES[i];
    }
    return STATE_NAMES[6];
}

// Legal transitions, derived from the real App::SetState() call sites:
//   kIdle        -> not_connected (disconnect) / listening (wake/space/chat) /
//                   speaking (proactive TTS) / music (track playing on connect
//                   or session-end music resume) / prompting (wake prompt plays)
//   kNotConnected -> idle (connected, no track) / music (connected while a
//                   track is still playing)
//   kListening  -> speaking (tts:start) / music (music.play) / idle (session
//                   end, manual stop) / not_connected (disconnect)
//   kSpeaking   -> listening (tts:stop) / music (music.play during TTS, or
//                   tts:stop resuming the session's music) / idle / not_connected
//   kMusic      -> not_connected (disconnect while music plays) / listening
//                   (track end, music.stop, wake over music) / speaking
//                   (tts:start over music) / idle (session end) / prompting
//                   (wake over music: paused, prompt plays before listening)
//   kPrompting  -> listening (prompt finished -> start the session) / idle
//                   (aborted) / not_connected (connection dropped mid-prompt) /
//                   music, speaking (a music.play or proactive tts:start races
//                   the wake prompt; without these edges the transition would
//                   be rejected and the device could stick in kPrompting)
bool DeviceStateMachine::IsValidTransition(DeviceState from, DeviceState to) const {
    if (from == to) {
        return true;
    }
    switch (from) {
        case DeviceState::kIdle:
            return to == DeviceState::kNotConnected ||
                   to == DeviceState::kListening || to == DeviceState::kSpeaking ||
                   to == DeviceState::kMusic || to == DeviceState::kPrompting;
        case DeviceState::kNotConnected:
            return to == DeviceState::kIdle || to == DeviceState::kMusic;
        case DeviceState::kListening:
            return to == DeviceState::kSpeaking || to == DeviceState::kMusic ||
                   to == DeviceState::kIdle || to == DeviceState::kNotConnected;
        case DeviceState::kSpeaking:
            return to == DeviceState::kListening || to == DeviceState::kMusic ||
                   to == DeviceState::kIdle || to == DeviceState::kNotConnected;
        case DeviceState::kMusic:
            return to == DeviceState::kNotConnected ||
                   to == DeviceState::kListening || to == DeviceState::kSpeaking ||
                   to == DeviceState::kIdle || to == DeviceState::kPrompting;
        case DeviceState::kPrompting:
            return to == DeviceState::kListening || to == DeviceState::kIdle ||
                   to == DeviceState::kNotConnected || to == DeviceState::kMusic ||
                   to == DeviceState::kSpeaking;
    }
    return false;
}

bool DeviceStateMachine::TransitionTo(DeviceState new_state) {
    const DeviceState old_state = state_.load();
    if (old_state == new_state) {
        return true;
    }
    if (!IsValidTransition(old_state, new_state)) {
        fprintf(stderr, "[state] invalid transition %s -> %s ignored\n", StateName(old_state),
                StateName(new_state));
        return false;
    }
    state_.store(new_state);
    NotifyStateChange(old_state, new_state);
    return true;
}

void DeviceStateMachine::AddStateChangeListener(StateListener cb) {
    std::lock_guard<std::mutex> lock(mutex_);
    listeners_.push_back(std::move(cb));
}

void DeviceStateMachine::NotifyStateChange(DeviceState old_state, DeviceState new_state) {
    std::vector<StateListener> callbacks;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        callbacks = listeners_;
    }
    for (const auto& cb : callbacks) {
        cb(old_state, new_state);
    }
}

}  // namespace xzcli
