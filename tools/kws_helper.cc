// Static keyword-spotter helper for the ReSpeaker Core v2 port.
//
// The board runs Debian 9 (glibc 2.24), but sherpa-onnx's arm builds require
// glibc >= 2.27 (and libstdc++ GLIBCXX_3.4.29 for the newer API). Instead of
// fighting the board glibc, this helper is cross-compiled as a FULLY STATIC
// armv7 executable (see respeaker/build_kws_helper.sh) and reuses the exact
// same sherpa-onnx wake-word implementation as the host client
// (src/wake_word_sherpa.cc -> WakeWordEngine::Create()).
//
// IPC: xiaozhi-cli passes an AF_UNIX SOCK_SEQPACKET socket fd in the
// XZ_KWS_FD environment variable. The helper reads raw mono int16 PCM frames
// (one datagram = one frame) from it and writes one datagram per event:
//     "READY"
//     "DETECTED 你好小智"
// Logs go to stderr. When XZ_KWS_FD is not set it falls back to stdin/stdout
// (used for offline testing with a file redirected to stdin).
//
// When a Silero VAD model is provided (--vad), the KWS only runs while speech
// is present (with a short pre-roll so the keyword onset is not cut). This
// keeps the A7 CPU low and the latency tight.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cerrno>
#include <string>
#include <vector>

#include <unistd.h>

#include "wake_word.h"
#include "sherpa-onnx/c-api/c-api.h"

namespace {

std::vector<std::string> Split(const std::string& s, char delim) {
    std::vector<std::string> out;
    std::string cur;
    for (char c : s) {
        if (c == delim) {
            if (!cur.empty()) out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

void Emit(int fd, const std::string& line) {
    std::string msg = line + "\n";
    size_t off = 0;
    while (off < msg.size()) {
        ssize_t n = write(fd, msg.data() + off, msg.size() - off);
        if (n > 0) {
            off += static_cast<size_t>(n);
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
}

const SherpaOnnxVoiceActivityDetector* CreateVad(const std::string& path,
                                                 int rate) {
    if (path.empty()) return nullptr;
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return nullptr;
    fclose(f);
    SherpaOnnxVadModelConfig config;
    memset(&config, 0, sizeof(config));
    config.silero_vad.model = path.c_str();
    config.silero_vad.threshold = 0.25f;
    config.silero_vad.min_speech_duration = 0.1f;
    config.silero_vad.min_silence_duration = 0.3f;
    config.silero_vad.max_speech_duration = 10.0f;
    config.silero_vad.window_size = 512;
    config.sample_rate = rate;
    config.num_threads = 1;
    config.provider = "cpu";
    config.debug = 0;
    return SherpaOnnxCreateVoiceActivityDetector(&config, 10.0f);
}

}  // namespace

int main(int argc, char** argv) {
    std::string model;
    std::string keywords = "你好小智";
    std::string vad_path;
    int rate = 16000;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            model = argv[++i];
        } else if (strcmp(argv[i], "--keywords") == 0 && i + 1 < argc) {
            keywords = argv[++i];
        } else if (strcmp(argv[i], "--vad") == 0 && i + 1 < argc) {
            vad_path = argv[++i];
        } else if (strcmp(argv[i], "--rate") == 0 && i + 1 < argc) {
            rate = atoi(argv[++i]);
        }
    }
    if (model.empty()) {
        fprintf(stderr, "usage: %s --model <dir> [--keywords a,b] [--vad model.onnx] [--rate 16000]\n",
                argv[0]);
        return 1;
    }

    int in_fd = STDIN_FILENO;
    int ev_fd = STDOUT_FILENO;
    const char* fdenv = getenv("XZ_KWS_FD");
    if (fdenv != nullptr && *fdenv != '\0') {
        const int fd = atoi(fdenv);
        in_fd = fd;
        ev_fd = fd;
    }

    auto engine = xzcli::WakeWordEngine::Create();
    if (!engine) {
        fprintf(stderr, "kws_helper: no engine\n");
        return 2;
    }
    engine->SetDetectedCallback([ev_fd](const std::string& ww) {
        Emit(ev_fd, "DETECTED " + ww);
    });
    if (!engine->Init(model, rate, Split(keywords, ','))) {
        fprintf(stderr, "kws_helper: init failed for model %s\n", model.c_str());
        return 3;
    }
    Emit(ev_fd, "READY");

    const SherpaOnnxVoiceActivityDetector* vad = CreateVad(vad_path, rate);
    if (vad != nullptr) {
        fprintf(stderr, "kws_helper: Silero VAD gating enabled (%s)\n",
                vad_path.c_str());
    } else {
        fprintf(stderr, "kws_helper: no VAD; running continuously\n");
    }
    long chunk_total = 0;
    long chunk_speech = 0;

    // Read raw int16 mono PCM. For a SEQPACKET socket each read returns one
    // frame; for a pipe/file the carry logic handles arbitrary boundaries.
    const size_t kChunk = 320;  // 20 ms @16k
    const int kPrerollChunks = 15;   // 300 ms pre-roll before speech onset
    const int kHangoverChunks = 20;  // keep decoding 400 ms after speech ends
    std::vector<unsigned char> raw(8192);
    std::vector<unsigned char> bytes;
    std::vector<int16_t> pcm;
    std::vector<int16_t> preroll;
    std::vector<float> fbuf;
    unsigned char leftover = 0;
    bool has_leftover = false;
    bool speaking = false;
    int hangover = 0;

    while (true) {
        ssize_t n = read(in_fd, raw.data(), raw.size());
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n == 0) break;  // EOF
        bytes.clear();
        if (has_leftover) bytes.push_back(leftover);
        bytes.insert(bytes.end(), raw.begin(), raw.begin() + n);
        const size_t nsamp = bytes.size() / sizeof(int16_t);
        has_leftover = (bytes.size() % sizeof(int16_t)) != 0;
        if (has_leftover) leftover = bytes.back();
        if (nsamp == 0) continue;
        pcm.resize(nsamp);
        memcpy(pcm.data(), bytes.data(), nsamp * sizeof(int16_t));

        if (vad == nullptr) {
            engine->Feed(pcm.data(), nsamp);
            continue;
        }

        // Silero VAD decides whether to run the (expensive) KWS.
        fbuf.resize(nsamp);
        for (size_t i = 0; i < nsamp; i++) {
            fbuf[i] = static_cast<float>(pcm[i]) / 32768.0f;
        }
        SherpaOnnxVoiceActivityDetectorAcceptWaveform(
            vad, fbuf.data(), static_cast<int32_t>(nsamp));
        const bool speech = SherpaOnnxVoiceActivityDetectorDetected(vad) != 0;
        chunk_total++;
        if (speech) chunk_speech++;
        if (getenv("XZ_KWS_DEBUG") != nullptr && (chunk_total % 50) == 0) {
            fprintf(stderr, "kws_helper: chunks=%ld speech=%ld\n", chunk_total,
                    chunk_speech);
        }

        if (speech) {
            if (!speaking) {
                // Onset: replay the pre-roll so the keyword start (hidden by the
                // VAD latency) still reaches the KWS.
                if (!preroll.empty()) {
                    engine->Feed(preroll.data(), preroll.size());
                    preroll.clear();
                }
                speaking = true;
            }
            hangover = 0;
            engine->Feed(pcm.data(), nsamp);
        } else if (speaking) {
            // Speech tail: keep feeding briefly so the KWS can finalize.
            engine->Feed(pcm.data(), nsamp);
            if (++hangover > kHangoverChunks) {
                speaking = false;
            }
        } else {
            // Silence: keep a rolling pre-roll window, do not decode.
            preroll.insert(preroll.end(), pcm.begin(), pcm.end());
            const size_t max_p = static_cast<size_t>(kPrerollChunks) * kChunk;
            if (preroll.size() > max_p) {
                preroll.erase(preroll.begin(),
                              preroll.begin() + (preroll.size() - max_p));
            }
        }
    }
    return 0;
}