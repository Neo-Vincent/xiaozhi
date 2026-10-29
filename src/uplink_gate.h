#ifndef XIAOZHI_CLI_UPLINK_GATE_H
#define XIAOZHI_CLI_UPLINK_GATE_H

#include <cstdint>

namespace xzcli {

// Speech-onset gate for the continuous-conversation uplink.
//
// The device used to stream the microphone to the server for the whole
// session, so any background speech/noise could be recognised as a command.
// This gate only opens after a sustained local-VAD speech onset and then stays
// open for the rest of the turn (the server does the endpointing). While it is
// closed the capture path can upload digital silence instead of the real room
// audio, which keeps the server's VAD timeline continuous without letting it
// hear random noise.
//
// The score is leaky rather than a strict "N consecutive frames" counter: a
// one-frame VAD dropout must not throw away an otherwise valid onset. A short
// click/cough (one or two frames) still decays before it can reach the
// threshold.
class UplinkGate {
public:
    // Minimum consecutive detected frames for a 300 ms open at 60 ms frames.
    // Called on the audio-capture thread only.
    bool Update(bool detected, int64_t now_ms, int open_ms, int frame_ms,
                int max_turn_ms, int cooldown_ms = 2000) {
        if (open_) {
            if (max_turn_ms > 0 && turn_started_ms_ > 0 &&
                now_ms - turn_started_ms_ > max_turn_ms) {
                // Safety valve: a gate stuck open (e.g. the server never
                // answered) must not upload forever. Close it and ignore
                // speech for a short cooldown so the same noise cannot
                // immediately reopen it.
                open_ = false;
                score_ = 0;
                turn_started_ms_ = 0;
                cooldown_until_ms_ = now_ms + cooldown_ms;
                return false;
            }
            return true;
        }
        if (now_ms < cooldown_until_ms_) {
            return false;
        }
        int need = 1;
        if (open_ms > 0 && frame_ms > 0) {
            need = (open_ms + frame_ms - 1) / frame_ms;
            if (need < 1) need = 1;
        }
        if (detected) {
            if (score_ < need) score_++;
        } else if (score_ > 0) {
            score_--;
        }
        if (score_ >= need) {
            open_ = true;
            score_ = 0;
            turn_started_ms_ = now_ms;
            return true;
        }
        return false;
    }

    void Reset() {
        open_ = false;
        score_ = 0;
        turn_started_ms_ = 0;
        cooldown_until_ms_ = 0;
    }

    bool open() const { return open_; }
    int64_t turn_started_ms() const { return turn_started_ms_; }

private:
    bool open_ = false;
    int score_ = 0;
    int64_t turn_started_ms_ = 0;
    int64_t cooldown_until_ms_ = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_UPLINK_GATE_H
