#include "state_machine.h"

#include <cstdio>
#include <utility>

namespace xzcli {

static const char* const STATE_NAMES[] = {
    "idle", "connecting", "listening", "speaking", "music", "prompting",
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
//   kIdle       -> connecting (reconnect) / listening (wake/space/chat) /
//                  speaking (proactive TTS) / music (track playing on connect
//                  or session-end music resume) / prompting (wake prompt plays)
//   kConnecting -> idle (connect/open fail) / music (reconnect while a track
//                  is playing) / listening
//   kListening  -> speaking (tts:start) / music (music.play) / idle (session
//                  end, manual stop, disconnect)
//   kSpeaking   -> listening (tts:stop) / music (music.play during TTS, or
//                  tts:stop resuming the session's music) / idle
//   kMusic      -> connecting (reconnect while music plays) / listening (track
//                  end, music.stop, wake over music) / speaking (tts:start
//                  over music) / idle (session end / disconnect) / prompting
//                  (wake over music: paused, prompt plays before listening)
//   kPrompting  -> listening (prompt finished -> start the session) / idle
//                  (aborted) / connecting (connection dropped mid-prompt)
bool DeviceStateMachine::IsValidTransition(DeviceState from, DeviceState to) const {
    if (from == to) {
        return true;
    }
    switch (from) {
        case DeviceState::kIdle:
            return to == DeviceState::kConnecting || to == DeviceState::kListening ||
                   to == DeviceState::kSpeaking || to == DeviceState::kMusic ||
                   to == DeviceState::kPrompting;
        case DeviceState::kConnecting:
            return to == DeviceState::kIdle || to == DeviceState::kListening ||
                   to == DeviceState::kMusic;
        case DeviceState::kListening:
            return to == DeviceState::kSpeaking || to == DeviceState::kMusic ||
                   to == DeviceState::kIdle;
        case DeviceState::kSpeaking:
            return to == DeviceState::kListening || to == DeviceState::kMusic ||
                   to == DeviceState::kIdle;
        case DeviceState::kMusic:
            return to == DeviceState::kConnecting || to == DeviceState::kListening ||
                   to == DeviceState::kSpeaking || to == DeviceState::kIdle ||
                   to == DeviceState::kPrompting;
        case DeviceState::kPrompting:
            return to == DeviceState::kListening || to == DeviceState::kIdle ||
                   to == DeviceState::kConnecting;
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
