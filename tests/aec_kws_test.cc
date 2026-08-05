// Reproduce the app's AEC pipeline on the host: read a RAW mic WAV (pre-gain),
// process with the exact WebRTC APM config from src/aec.cc, apply +18dB gain,
// and feed to the KWS engine to test wake-word survival.
//
//   aec_kws_test <model_dir> <keyword> <raw_wav> <mode>
//     mode 0 = no AEC, gain only
//     mode 1 = AEC then gain   (exact app order)
//     mode 2 = gain then AEC   (gain before AEC)
//     mode 3 = AEC then gain, AEC modules disabled per <disable>
//   optional [disable:ns|ts|hpf|gc] (comma list, only with mode 3)
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "aec.h"
#include "wake_word.h"

#include <modules/audio_processing/include/audio_processing.h>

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
    if (argc < 5) {
        fprintf(stderr, "usage: %s <model_dir> <keyword> <raw_wav> <mode> [disable]\n", argv[0]);
        return 1;
    }
    const std::string model_dir = argv[1];
    const std::string keyword = argv[2];
    const std::string wav_path = argv[3];
    const int mode = atoi(argv[4]);
    std::string disable;
    if (argc >= 6) disable = argv[5];

    std::vector<int16_t> pcm;
    int sr = 0;
    if (!ReadWav(wav_path, pcm, sr)) {
        fprintf(stderr, "cannot read wav: %s\n", wav_path.c_str());
        return 1;
    }
    fprintf(stderr, "wav: %zu samples (%d Hz), mode=%d disable=%s\n",
            pcm.size(), sr, mode, disable.c_str());

    std::unique_ptr<xzcli::Aec> aec;
    if (mode == 1 || mode == 2 || mode == 3) {
        aec = std::make_unique<xzcli::Aec>();
        if (!aec->Init(16000, 60)) {
            fprintf(stderr, "AEC init failed\n");
            return 1;
        }
        if (mode == 3 && !disable.empty()) {
            auto* apm = static_cast<webrtc::AudioProcessing*>(aec->RawApm());
            webrtc::AudioProcessing::Config c = apm->GetConfig();
            if (disable.find("ns") != std::string::npos) c.noise_suppression.enabled = false;
            if (disable.find("ts") != std::string::npos) c.transient_suppression.enabled = false;
            if (disable.find("hpf") != std::string::npos) c.high_pass_filter.enabled = false;
            if (disable.find("gc") != std::string::npos) c.gain_controller1.enabled = false;
            apm->ApplyConfig(c);
        }
    }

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
    while (off + frame <= pcm.size()) {
        std::memcpy(buf.data(), pcm.data() + off, frame * sizeof(int16_t));
        if (mode == 1 || mode == 3) {
            aec->ProcessCapture(buf.data(), frame);   // AEC first
            for (auto& s : buf) {
                int32_t v = static_cast<int32_t>(static_cast<double>(s) * gain);
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                s = static_cast<int16_t>(v);
            }
        } else if (mode == 2) {
            for (auto& s : buf) {
                int32_t v = static_cast<int32_t>(static_cast<double>(s) * gain);
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                s = static_cast<int16_t>(v);
            }
            aec->ProcessCapture(buf.data(), frame);   // gain first
        } else {
            for (auto& s : buf) {
                int32_t v = static_cast<int32_t>(static_cast<double>(s) * gain);
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                s = static_cast<int16_t>(v);
            }
        }
        engine->Feed(buf.data(), frame);
        off += frame;
    }
    printf("total detected: %d\n", detected);
    return detected > 0 ? 0 : 1;
}
