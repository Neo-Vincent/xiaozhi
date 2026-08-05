// Offline wake-word verification: feed a recorded 16k WAV into the KWS engine
// with a given keyword and report detections. Reuses the exact engine code.
//
//   wake_wav_test <model_dir> <keyword> <wav> [start_sec]
//
// Used to verify the R1's real mic capture offline (a recorded WAV pulled off
// the device), isolating the model from the device/audio path.
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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
    if (argc < 4) {
        fprintf(stderr, "usage: %s <model_dir> <keyword> <wav> [start_sec]\n", argv[0]);
        return 1;
    }
    const std::string model_dir = argv[1];
    const std::string keyword = argv[2];
    const std::string wav_path = argv[3];
    int start_sec = argc > 4 ? atoi(argv[4]) : 0;

    std::vector<int16_t> pcm;
    int sr = 0;
    if (!ReadWav(wav_path, pcm, sr)) {
        fprintf(stderr, "cannot read wav: %s\n", wav_path.c_str());
        return 1;
    }
    fprintf(stderr, "wav: %zu samples (%d Hz), keyword=%s\n", pcm.size(), sr, keyword.c_str());

    auto engine = xzcli::WakeWordEngine::Create();
    if (engine == nullptr) {
        fprintf(stderr, "no engine\n");
        return 1;
    }
    int detected = 0;
    engine->SetDetectedCallback([&](const std::string& ww) {
        printf(">>> DETECTED: %s\n", ww.c_str());
        detected++;
    });
    if (!engine->Init(model_dir, 16000, {keyword})) {
        fprintf(stderr, "engine init failed\n");
        return 1;
    }

    // Feed frame-by-frame (960 samples = 60ms), skipping to start_sec.
    size_t off = static_cast<size_t>(start_sec) * 16000;
    const size_t frame = 960;
    while (off + frame <= pcm.size()) {
        engine->Feed(pcm.data() + off, frame);
        off += frame;
    }
    printf("total detected: %d\n", detected);
    return detected > 0 ? 0 : 1;
}
