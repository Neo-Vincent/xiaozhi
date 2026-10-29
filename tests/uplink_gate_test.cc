// Unit tests for UplinkGate (src/uplink_gate.h).
//
// The gate decides when the continuous-conversation mic stream may upload real
// audio: a sustained local-VAD onset opens it, a short click does not, and the
// max-turn safety valve closes it after too long without a reply.
#include <cstdio>

#include "uplink_gate.h"

using namespace xzcli;

static int g_failures = 0;

#define CHECK(cond)                                                         \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                   \
        }                                                                   \
    } while (0)

int main() {
    constexpr int kFrameMs = 60;
    constexpr int kOpenMs = 300;  // 5 frames
    constexpr int kMaxTurnMs = 15000;

    // Starts closed.
    {
        UplinkGate gate;
        CHECK(!gate.open());
        CHECK(gate.Update(false, 0, kOpenMs, kFrameMs, kMaxTurnMs) == false);
        CHECK(!gate.open());
    }

    // A single spike / short cough must not open the gate.
    {
        UplinkGate gate;
        int64_t now = 0;
        CHECK(!gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs));
        now += kFrameMs;
        for (int i = 0; i < 8; i++) {
            CHECK(!gate.Update(false, now, kOpenMs, kFrameMs, kMaxTurnMs));
            now += kFrameMs;
        }
        CHECK(!gate.open());
    }

    // Four frames then a dropout then two more: the leaky score still reaches
    // the threshold (a brief VAD flicker must not discard the onset).
    {
        UplinkGate gate;
        int64_t now = 0;
        for (int i = 0; i < 4; i++) {
            CHECK(!gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs));
            now += kFrameMs;
        }
        CHECK(!gate.Update(false, now, kOpenMs, kFrameMs, kMaxTurnMs));
        now += kFrameMs;
        CHECK(!gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs));
        now += kFrameMs;
        CHECK(gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs));
        CHECK(gate.open());
    }

    // Once open it stays open regardless of subsequent VAD decisions.
    {
        UplinkGate gate;
        int64_t now = 0;
        for (int i = 0; i < 5; i++) {
            gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs);
            now += kFrameMs;
        }
        CHECK(gate.open());
        for (int i = 0; i < 20; i++) {
            CHECK(gate.Update(false, now, kOpenMs, kFrameMs, kMaxTurnMs));
            now += kFrameMs;
        }
        CHECK(gate.open());
    }

    // Max-turn safety valve: closes after the limit and applies a cooldown so
    // the same noise cannot reopen it immediately.
    {
        UplinkGate gate;
        int64_t now = 0;
        for (int i = 0; i < 5; i++) {
            gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs);
            now += kFrameMs;
        }
        CHECK(gate.open());
        now += kMaxTurnMs + 1;
        CHECK(!gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs));
        CHECK(!gate.open());
        // Still inside the 2000 ms cooldown.
        now += 500;
        CHECK(!gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs));
        // After the cooldown + a full onset it can open again.
        now += 2000;
        for (int i = 0; i < 5; i++) {
            gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs);
            now += kFrameMs;
        }
        CHECK(gate.open());
    }

    // Reset closes the gate immediately.
    {
        UplinkGate gate;
        int64_t now = 0;
        for (int i = 0; i < 5; i++) {
            gate.Update(true, now, kOpenMs, kFrameMs, kMaxTurnMs);
            now += kFrameMs;
        }
        CHECK(gate.open());
        gate.Reset();
        CHECK(!gate.open());
        CHECK(!gate.Update(false, now, kOpenMs, kFrameMs, kMaxTurnMs));
    }

    // open_ms=0 means open on the first detected frame.
    {
        UplinkGate gate;
        CHECK(gate.Update(true, 0, 0, kFrameMs, kMaxTurnMs));
        CHECK(gate.open());
    }

    if (g_failures == 0) {
        fprintf(stderr, "uplink_gate_test: OK\n");
        return 0;
    }
    fprintf(stderr, "uplink_gate_test: %d failure(s)\n", g_failures);
    return 1;
}
