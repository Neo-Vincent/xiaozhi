// Unit test for the streaming resampler.
#include <cmath>
#include <cstdio>
#include <vector>

#include "resampler.h"

using namespace xzcli;

static int failures = 0;
#define CHECK(cond) \
    do {                                            \
        if (!(cond)) {                              \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, #cond); \
            failures++;                             \
        }                                           \
    } while (0)

int main() {
    // 48k -> 16k downsampling (R1 mic array case).
    Resampler r;
    r.Configure(48000, 16000);
    CHECK(r.ratio() > 0.33f && r.ratio() < 0.34f);

    // 1 second of 1 kHz sine at 48k.
    std::vector<int16_t> in(48000);
    for (int i = 0; i < 48000; i++) {
        in[i] = static_cast<int16_t>(8000 * std::sin(2 * M_PI * 1000.0 * i / 48000.0));
    }
    std::vector<int16_t> out;
    r.Process(in.data(), in.size(), out);
    // Deferred tail (the chunk-boundary fix) is emitted by Flush().
    std::vector<int16_t> tail;
    r.Flush(tail);
    out.insert(out.end(), tail.begin(), tail.end());
    // Expect ~16000 output samples (1 sec at 16k), allow small tolerance.
    size_t expected = static_cast<size_t>(16000.0f);
    CHECK(std::abs(static_cast<long>(out.size()) - static_cast<long>(expected)) < 4);
    CHECK(!out.empty());
    // Check max amplitude preserved roughly (resampled sine should still be ~8000).
    int mx = 0;
    for (size_t i = 0; i < out.size(); i++) {
        if (std::abs(static_cast<int>(out[i])) > mx) mx = std::abs(static_cast<int>(out[i]));
    }
    CHECK(mx > 6000);
    printf("48k->16k: in=%zu out=%zu max=%d\n", in.size(), out.size(), mx);

    // Upsampling 16k -> 48k.
    Resampler up;
    up.Configure(16000, 48000);
    std::vector<int16_t> in16(16000);
    for (int i = 0; i < 16000; i++) {
        in16[i] = static_cast<int16_t>(8000 * std::sin(2 * M_PI * 1000.0 * i / 16000.0));
    }
    std::vector<int16_t> out48;
    up.Process(in16.data(), in16.size(), out48);
    std::vector<int16_t> tail48;
    up.Flush(tail48);
    out48.insert(out48.end(), tail48.begin(), tail48.end());
    CHECK(std::abs(static_cast<long>(out48.size()) - 48000L) < 8);
    printf("16k->48k: in=%zu out=%zu\n", in16.size(), out48.size());

    if (failures == 0) {
        printf("ALL RESAMPLER TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", failures);
    return 1;
}
