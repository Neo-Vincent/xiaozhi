// Verify the AlsaAudioIO capture path (the exact code the xiaozhi CLI/APK
// uses) produces real audio on the R1. Prints per-second peak/RMS of the mono
// 16-bit frames delivered to the capture callback.
//
// Usage: xz_cap_test [-i <capture-dev>] [-r <app-rate>] [-s <secs>]
#include <cstdio>
#include <cstdlib>
#include <string>
#include <time.h>

#include "audio_io.h"

int main(int argc, char** argv) {
    std::string input = "plughw:1,0";
    int rate = 16000;
    int secs = 8;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&]() -> const char* {
            if (i + 1 < argc) return argv[++i];
            return nullptr;
        };
        if (a == "-i") {
            const char* v = next();
            if (v) input = v;
        } else if (a == "-r") {
            const char* v = next();
            if (v) rate = std::atoi(v);
        } else if (a == "-s") {
            const char* v = next();
            if (v) secs = std::atoi(v);
        } else {
            fprintf(stderr, "unknown arg %s\n", a.c_str());
            return 1;
        }
    }

    auto io = xzcli::CreateAudioIO();
    io->SetDevices(input, "plughw:2,0");
    io->SetCaptureCallback([](const int16_t* data, size_t samples) {
        static size_t acc = 0;
        static int peak = 0;
        static long long sq = 0;
        for (size_t i = 0; i < samples; i++) {
            int a = data[i] < 0 ? -data[i] : data[i];
            if (a > peak) peak = a;
            sq += static_cast<long long>(data[i]) * data[i];
        }
        acc += samples;
        if (acc >= 16000) {  // ~1 s of audio
            int rms = static_cast<int>(sq / static_cast<long long>(acc));
            fprintf(stderr, "[cap] %zu s: peak=%d rms=%d\n", acc / 16000,
                    peak, rms);
            acc = 0;
            peak = 0;
            sq = 0;
        }
    });
    if (!io->Init(rate, rate / 10)) {
        fprintf(stderr, "[cap] Init failed\n");
        return 1;
    }
    if (!io->Start()) {
        fprintf(stderr, "[cap] Start failed\n");
        return 1;
    }
    fprintf(stderr, "[cap] capturing from %s @ %d Hz for %d s...\n",
            input.c_str(), rate, secs);
    for (int i = 0; i < secs; i++) {
        // Simple sleep loop (no unistd.h dependency issues on Android).
        struct timespec ts;
        ts.tv_sec = 1;
        ts.tv_nsec = 0;
        nanosleep(&ts, nullptr);
    }
    io->Stop();
    return 0;
}
