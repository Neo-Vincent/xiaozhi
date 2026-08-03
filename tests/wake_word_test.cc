// Wake word engine integration test: loads the model and processes PCM.
#include <cstdio>
#include <cstring>
#include <vector>

#include "wake_word.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <model_dir>\n", argv[0]);
        return 1;
    }
    auto engine = xzcli::WakeWordEngine::Create();
    if (engine == nullptr) {
        fprintf(stderr, "FAIL: no wake word engine available\n");
        return 1;
    }
    int detected = 0;
    engine->SetDetectedCallback([&](const std::string& ww) {
        printf("DETECTED: %s\n", ww.c_str());
        detected++;
    });
    if (!engine->Init(argv[1], 16000)) {
        fprintf(stderr, "FAIL: engine init\n");
        return 1;
    }
    printf("engine initialized\n");

    // Feed 3 seconds of silence followed by 1 second of noise; engine must not crash.
    std::vector<int16_t> pcm(16000 * 4);
    for (size_t i = 0; i < pcm.size(); i++) {
        // Silence for first 3s, then a 440Hz tone.
        if (i < 16000 * 3) {
            pcm[i] = 0;
        } else {
            pcm[i] = static_cast<int16_t>(3000 * (i % 2 ? 1 : -1));
        }
    }
    engine->Feed(pcm.data(), pcm.size());
    printf("processed %zu samples, detected=%d\n", pcm.size(), detected);
    printf("RESULT: PASS (model loaded and processed audio)\n");
    return 0;
}
