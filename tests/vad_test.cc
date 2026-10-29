// Unit tests for VadDetector (src/vad.cc).
//
// Covers:
//   - the energy-fallback speech decision + hangover (no MNN model compiled in),
//   - the level meter,
//   - the Process()/Reset() cross-thread serialization added to fix the
//     event-loop vs audio-capture-thread data race (H4). The concurrency case
//     is a stress test: build with -DXZ_TEST_TSAN=ON and ThreadSanitizer turns
//     the old unsynchronized `silent_frames_`/neural-state accesses into a hard
//     failure.
#include <atomic>
#include <cmath>
#include <cstdio>
#include <thread>
#include <vector>

#include "vad.h"

using namespace xzcli;

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

namespace {
constexpr size_t kFrame = 960;  // 60 ms @ 16 kHz

std::vector<int16_t> MakeSilence(size_t n) { return std::vector<int16_t>(n, 0); }

std::vector<int16_t> MakeTone(size_t n, int amplitude) {
    std::vector<int16_t> v(n);
    for (size_t i = 0; i < n; i++) {
        v[i] = static_cast<int16_t>(
            amplitude * std::sin(2.0 * 3.14159265358979 * 440.0 * i / 16000.0));
    }
    return v;
}
}  // namespace

static void TestInitialState() {
    VadDetector vad;
    CHECK(!vad.speaking());
    CHECK(vad.level() == 0);
}

// No neural model -> Init returns false and the detector uses the energy
// hysteresis path.
static void TestEnergyFallback() {
    VadDetector vad;
    CHECK(!vad.Init("", 16000, 60, -50.0, 0.25f));

    const auto quiet = MakeSilence(kFrame);
    const auto loud = MakeTone(kFrame, 8000);

    vad.Process(quiet.data(), quiet.size());
    CHECK(!vad.speaking());

    vad.Process(loud.data(), loud.size());
    CHECK(vad.speaking());
    CHECK(vad.detected());

    // A single silent frame stays inside the hangover window (3 frames): the
    // public speaking() state persists, but the raw detected() decision drops
    // immediately (the uplink gate relies on this distinction).
    vad.Process(quiet.data(), quiet.size());
    CHECK(vad.speaking());
    CHECK(!vad.detected());

    // Sustained silence closes the utterance.
    for (int i = 0; i < 4; i++) {
        vad.Process(quiet.data(), quiet.size());
    }
    CHECK(!vad.speaking());
}

static void TestLevelMeter() {
    VadDetector vad;
    const auto quiet = MakeSilence(kFrame);
    const auto loud = MakeTone(kFrame, 8000);

    vad.Process(quiet.data(), quiet.size());
    const int quiet_level = vad.level();
    vad.Process(loud.data(), loud.size());
    const int loud_level = vad.level();

    CHECK(quiet_level == 0);
    CHECK(loud_level > quiet_level);
    CHECK(loud_level <= 100);
}

// Process() (capture thread) and Reset() (event loop) must be safe to call
// concurrently. Run a producer + getter reader loop while repeatedly resetting;
// reaching the end without a crash/deadlock is the pass condition (and TSan
// verifies there is no data race).
static void TestConcurrentProcessReset() {
    VadDetector vad;
    vad.Init("", 16000, 60, -50.0, 0.25f);
    const auto loud = MakeTone(kFrame, 6000);

    std::atomic<bool> stop{false};
    std::thread producer([&] {
        while (!stop.load()) {
            vad.Process(loud.data(), loud.size());
        }
    });
    std::thread reader([&] {
        while (!stop.load()) {
            (void)vad.speaking();
            (void)vad.level();
        }
    });

    for (int i = 0; i < 4000; i++) {
        vad.Reset();
    }
    stop.store(true);
    producer.join();
    reader.join();
    CHECK(true);  // survived the stress
}

int main() {
    TestInitialState();
    TestEnergyFallback();
    TestLevelMeter();
    TestConcurrentProcessReset();

    if (g_failures == 0) {
        printf("ALL VAD TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", g_failures);
    return 1;
}
