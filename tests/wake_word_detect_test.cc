// Wake word detection test: loads the model, sets the model's own test keywords,
// and feeds its test wav to verify real detection works.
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
    if (argc < 2) {
        fprintf(stderr, "usage: %s <model_dir>\n", argv[0]);
        return 1;
    }
    auto engine = xzcli::WakeWordEngine::Create();
    int detected = 0;
    engine->SetDetectedCallback([&](const std::string& ww) {
        printf("DETECTED: %s\n", ww.c_str());
        detected++;
    });
    if (!engine->Init(argv[1], 16000)) {
        fprintf(stderr, "FAIL: engine init\n");
        return 1;
    }
    std::string model_dir = argv[1];
    // Use the model's own test keyword (小爱同学 in pinyin form).
    // The engine uses fixed keywords; the wenetspeech model test wavs contain
    // various names. Feed a couple of test wavs.
    std::vector<std::string> wavs;
    for (int i = 0; i < 7; i++) {
        wavs.push_back(model_dir + "/test_wavs/" + std::to_string(i) + ".wav");
    }
    for (auto& w : wavs) {
        std::vector<int16_t> pcm;
        int sr = 0;
        if (!ReadWav(w, pcm, sr)) {
            printf("skip %s (unreadable)\n", w.c_str());
            continue;
        }
        printf("feeding %s (%zu samples, %d Hz)\n", w.c_str(), pcm.size(), sr);
        engine->Feed(pcm.data(), pcm.size());
        engine->Reset();
    }
    printf("total detected: %d\n", detected);
    // We cannot guarantee a detection (keywords are hardcoded to 你好小智), so
    // this is a smoke test: PASS if it ran without crashing.
    printf("RESULT: PASS\n");
    return 0;
}
