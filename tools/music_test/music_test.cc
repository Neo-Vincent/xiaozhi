// Standalone media-player test: plays one mp3 URL to completion via the OpenSL
// ES backend + MediaPlayer, isolating the music playback pipeline from the app
// state machine. Exits 0 only if the track ended NATURALLY (track_ended fired).
//
//   music_test <mp3-url>
//
// Run on the R1 (Android, OpenSL ES) to reproduce/verify the mid-playback
// device stall and the keep-alive recovery.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "audio_io.h"
#include "log.h"
#include "mcp/media_player_impl.h"

using namespace xzcli;

namespace {
// How often to nudge the (R1-flaky) OpenSL device while music plays.
constexpr int kKeepAliveMs = 2000;
// Overall test timeout: the song is ~4.5 min; give it plenty of margin.
constexpr int kTestTimeoutSec = 8 * 60;
}  // namespace

int main(int argc, char** argv) {
    bool with_mic = false;
    int busy_percent = 0;  // --busy <p>[:n] : burn ~p% of a core in n busy threads
                           // (default n=1), simulating the app's AEC+KWS
                           // processing load in the SAME process as the player.
    int busy_threads = 1;
    const char* url = nullptr;
    for (int i = 1; i < argc; i++) {
        if (std::strcmp(argv[i], "--with-mic") == 0) {
            with_mic = true;
        } else if (std::strcmp(argv[i], "--busy") == 0 && i + 1 < argc) {
            std::string spec = argv[++i];
            size_t colon = spec.find(':');
            busy_percent = std::atoi(spec.substr(0, colon).c_str());
            if (colon != std::string::npos) {
                busy_threads = std::atoi(spec.substr(colon + 1).c_str());
                if (busy_threads < 1) busy_threads = 1;
            }
        } else {
            url = argv[i];
        }
    }
    if (url == nullptr) {
        fprintf(stderr, "usage: %s [--with-mic] [--busy <pct>[:nthreads]] <mp3-url>\n", argv[0]);
        return 1;
    }
    const std::string url_str = url;

    auto audio = CreateAudioIO();
    if (!audio) {
        fprintf(stderr, "[test] CreateAudioIO failed\n");
        return 1;
    }
    audio->SetPlaybackRate(44100);
    if (with_mic) {
        // A capture callback keeps the AudioRecord path alive (mimics the app's
        // mic capture + VAD during music). This tests whether simultaneous
        // capture + playback stalls the R1's audio HAL.
        audio->SetCaptureCallback([](const int16_t*, size_t) {});
    }
    if (!audio->Init(16000, 16000 * 60 / 1000)) {
        fprintf(stderr, "[test] audio init failed\n");
        return 1;
    }
    if (!audio->Start()) {
        fprintf(stderr, "[test] audio start failed\n");
        return 1;
    }
    fprintf(stderr, "[test] audio ready (%d Hz, dev %d Hz)%s\n", audio->sample_rate(),
            audio->device_rate(), with_mic ? " WITH mic" : " (playback only)");

    std::atomic<bool> running{true};
    std::vector<std::thread> busy_threads_v;
    if (busy_percent > 0) {
        // Burn ~busy_percent of a core in `busy_threads` threads continuously,
        // like the app's capture thread + onnxruntime KWS worker pool does in
        // the same process.
        const auto busy_for = std::chrono::microseconds(static_cast<int64_t>(busy_percent) * 1000);
        const auto idle_for = std::chrono::microseconds(
            static_cast<int64_t>(100 - busy_percent) * 1000 > 0
                ? static_cast<int64_t>(100 - busy_percent) * 1000
                : 1);
        for (int t = 0; t < busy_threads; t++) {
            busy_threads_v.emplace_back([&running, busy_for, idle_for, busy_percent]() {
                while (running.load()) {
                    auto t0 = std::chrono::steady_clock::now();
                    volatile double acc = 0.0;
                    while (std::chrono::duration_cast<std::chrono::microseconds>(
                               std::chrono::steady_clock::now() - t0) < busy_for) {
                        acc += 1.000001;
                    }
                    (void)acc;
                    std::this_thread::sleep_for(idle_for);
                }
            });
        }
        fprintf(stderr, "[test] busy: %d threads x ~%d%% of a core\n", busy_threads,
                busy_percent);
    }

    MediaPlayer player(audio.get());
    std::atomic<int> ended{0};
    std::atomic<int> observed_playing{0};
    player.SetStateObserver([&](IMediaPlayer::PlayerState s) {
        fprintf(stderr, "[obs] player state -> %d (%s)\n", static_cast<int>(s),
                s == IMediaPlayer::PlayerState::kIdle ? "idle"
                : s == IMediaPlayer::PlayerState::kPlaying ? "playing"
                                                          : "paused");
        if (s == IMediaPlayer::PlayerState::kPlaying) {
            observed_playing = 1;
        }
    });
    player.SetTrackEndedCallback([&]() {
        fprintf(stderr, "[test] >>> TRACK ENDED NATURALLY <<<\n");
        ended = 1;
    });

    fprintf(stderr, "[test] playing: %s\n", url_str.c_str());
    const auto t0 = std::chrono::steady_clock::now();
    if (!player.Play(url_str)) {
        fprintf(stderr, "[test] play FAILED\n");
        audio->Stop();
        return 1;
    }

    int keepalive_ms = 0;
    while (ended.load() == 0) {
        const auto now = std::chrono::steady_clock::now();
        const int elapsed_s =
            static_cast<int>(std::chrono::duration_cast<std::chrono::seconds>(now - t0).count());
        if (elapsed_s > kTestTimeoutSec) {
            fprintf(stderr, "[test] TIMEOUT after %d s; track did not end naturally\n",
                    elapsed_s);
            player.Stop();
            audio->Stop();
            return 2;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        keepalive_ms += 100;
        if (keepalive_ms >= kKeepAliveMs) {
            keepalive_ms = 0;
            audio->KeepPlaybackAlive();
            fprintf(stderr, "[test] t=%4ds keep-alive (state=%d)\n", elapsed_s,
                    static_cast<int>(player.State()));
        }
    }

    // The observer/track_ended fired: let the tail of the ring flush, then stop
    // cleanly and verify a clean exit path.
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const auto tend = std::chrono::steady_clock::now();
    const int total_s = static_cast<int>(
        std::chrono::duration_cast<std::chrono::seconds>(tend - t0).count());
    fprintf(stderr, "[test] played to completion in ~%d s; stopping cleanly\n", total_s);
    player.Stop();
    audio->Stop();
    running = false;
    for (auto& t : busy_threads_v) {
        if (t.joinable()) t.join();
    }
    fprintf(stderr, "[test] OK\n");
    return 0;
}
