// Reproduce the app's EXACT idle wake path on the host:
//   raw mic -> mic_gain (+18dB) -> AEC (AEC3+NS+TS+HPF+GC)
//            -> VAD (energy pre-gate + Silero) -> if speaking feed KWS,
//               else reset KWS after 15 silent frames (0.9s)
//
// This is the true reproduction of app.cc's AudioCaptureHandler idle branch.
//   aec_vad_kws_test <model_dir> <vad_model> <keyword> <raw_wav> <start_sec> <aec:0|1>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "aec.h"
#include "vad.h"
#include "wake_word.h"

static bool ReadWav(const std::string& path, std::vector<int16_t>& pcm, int& sr) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    if (fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        fclose(f);
        return false;
    }
    fclose(f);
    if (buf.size() < 44) return false;
    sr = int(buf[24]) | (int(buf[25]) << 8) | (int(buf[26]) << 16) | (int(buf[27]) << 24);
    size_t data_start = 44;
    pcm.resize((buf.size() - data_start) / 2);
    for (size_t i = 0; i < pcm.size(); i++) {
        int16_t v = int16_t(buf[data_start + 2 * i]) | (int16_t(buf[data_start + 2 * i + 1]) << 8);
        pcm[i] = v;
    }
    return true;
}

int main(int argc, char** argv) {
    if (argc < 6) {
        fprintf(stderr, "usage: %s <model_dir> <vad_model> <keyword> <raw_wav> <aec:0|1> [noreSet]\n", argv[0]);
        return 1;
    }
    const std::string model_dir = argv[1];
    const std::string vad_model = argv[2];
    const std::string keyword = argv[3];
    const std::string wav_path = argv[4];
    const int use_aec = atoi(argv[5]);
    int kResetAfterSilent = 15;  // matches app.cc
    if (argc >= 7 && std::string(argv[6]) == "noreset") kResetAfterSilent = 0;

    std::vector<int16_t> pcm;
    int sr = 0;
    if (!ReadWav(wav_path, pcm, sr)) {
        fprintf(stderr, "cannot read wav: %s\n", wav_path.c_str());
        return 1;
    }
    fprintf(stderr, "wav: %zu samples (%d Hz), aec=%d\n", pcm.size(), sr, use_aec);

    std::unique_ptr<xzcli::Aec> aec;
    if (use_aec) {
        aec = std::make_unique<xzcli::Aec>();
        if (!aec->Init(16000, 60)) { fprintf(stderr, "AEC init failed\n"); return 1; }
    }

    xzcli::VadDetector vad;
    bool vad_ok = vad.Init(vad_model, 16000, 60);
    fprintf(stderr, "VAD neural=%d\n", vad_ok ? 1 : 0);

    auto engine = xzcli::WakeWordEngine::Create();
    int detected = 0;
    engine->SetDetectedCallback([&](const std::string& ww) {
        printf(">>> DETECTED: %s\n", ww.c_str());
        detected++;
    });
    if (!engine->Init(model_dir, 16000, {keyword})) {
        fprintf(stderr, "engine init failed\n");
        return 1;
    }

    const size_t frame = 960;
    const double gain = 7.9433;  // +18 dB
    std::vector<int16_t> buf(frame);
    size_t off = 0;
    int silent_frames = 0;
    while (off + frame <= pcm.size()) {
        std::memcpy(buf.data(), pcm.data() + off, frame * sizeof(int16_t));
        // gain before AEC (fixed order)
        for (auto& s : buf) {
            int32_t v = static_cast<int32_t>(static_cast<double>(s) * gain);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            s = static_cast<int16_t>(v);
        }
        if (aec) aec->ProcessCapture(buf.data(), frame);

        vad.Process(buf.data(), frame);
        if (kResetAfterSilent > 0 && !vad.speaking() && ++silent_frames > kResetAfterSilent) {
            engine->Reset();
        }
        if (vad.speaking()) silent_frames = 0;
        // Always feed; VAD only drives the reset (pre-roll for the KWS so the
        // first speech frame is not the first frame the stream ever sees).
        engine->Feed(buf.data(), frame);
        off += frame;
    }
    printf("total detected: %d\n", detected);
    return detected > 0 ? 0 : 1;
}
