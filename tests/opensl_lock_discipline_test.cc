// Static regression guard for the OpenSL playback self-deadlock.
//
// OpenSlAudioIO is Android-only (it links libOpenSLES), so it cannot be
// exercised on the host. This test inspects the source instead and enforces the
// locking discipline that the fix relies on:
//
//   * KeepPlaybackAlive() already holds play_mutex_, so it must call the
//     lock-assuming PumpPlaybackLocked(), NEVER the lock-taking PumpPlayback()
//     (doing so locked a non-recursive std::mutex twice on the event-loop thread
//     and froze the whole device in kSpeaking: "播报中" + wake unresponsive).
//   * PumpPlaybackLocked() must not lock play_mutex_ itself.
//   * PumpPlayback() must take play_mutex_ and delegate to PumpPlaybackLocked().
//
// Usage: opensl_lock_discipline_test <path-to-audio_io_opensl.cc>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

static int g_failures = 0;

#define CHECK(cond)                                                        \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            g_failures++;                                                  \
        }                                                                  \
    } while (0)

// Return the body (text inside the outermost braces) of the first function
// definition containing `signature` in the source, or "" if not found.
static std::string ExtractFunctionBody(const std::string& src,
                                       const std::string& signature) {
    size_t pos = src.find(signature);
    if (pos == std::string::npos) {
        return "";
    }
    size_t open = src.find('{', pos);
    if (open == std::string::npos) {
        return "";
    }
    int depth = 0;
    for (size_t i = open; i < src.size(); i++) {
        if (src[i] == '{') {
            depth++;
        } else if (src[i] == '}') {
            depth--;
            if (depth == 0) {
                return src.substr(open, i - open + 1);
            }
        }
    }
    return "";
}

static bool Contains(const std::string& hay, const std::string& needle) {
    return hay.find(needle) != std::string::npos;
}

int main(int argc, char** argv) {
    const std::string path =
        argc > 1 ? argv[1] : "src/audio_io_opensl.cc";
    std::ifstream in(path);
    if (!in) {
        fprintf(stderr, "SKIP: cannot open %s\n", path.c_str());
        return 0;  // don't fail the suite if the path is unavailable
    }
    std::string src((std::istreambuf_iterator<char>(in)),
                    std::istreambuf_iterator<char>());

    const std::string keep = ExtractFunctionBody(src, "OpenSlAudioIO::KeepPlaybackAlive");
    const std::string locked = ExtractFunctionBody(src, "OpenSlAudioIO::PumpPlaybackLocked");
    const std::string pump = ExtractFunctionBody(src, "OpenSlAudioIO::PumpPlayback()");

    CHECK(!keep.empty());
    CHECK(!locked.empty());
    CHECK(!pump.empty());

    // KeepPlaybackAlive must use the lock-assuming helper and must never call
    // the lock-taking PumpPlayback().
    CHECK(Contains(keep, "PumpPlaybackLocked("));
    CHECK(!Contains(keep, "PumpPlayback("));

    // PumpPlaybackLocked runs with play_mutex_ already held: it must not lock.
    CHECK(!Contains(locked, "play_mutex_"));
    CHECK(!Contains(locked, "lock_guard"));
    CHECK(!Contains(locked, "unique_lock"));

    // PumpPlayback is the only place that takes the lock, then delegates.
    CHECK(Contains(pump, "play_mutex_"));
    CHECK(Contains(pump, "PumpPlaybackLocked("));

    if (g_failures == 0) {
        fprintf(stderr, "opensl_lock_discipline_test: all passed\n");
        return 0;
    }
    fprintf(stderr, "opensl_lock_discipline_test: %d failure(s)\n", g_failures);
    return 1;
}
