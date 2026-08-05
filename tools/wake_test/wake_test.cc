// Wake-word test tool (Android APK).
//
// Captures the mic through the SAME OpenSL ES path the engine uses, applies the
// same fixed mic gain, and feeds the PCM to the sherpa-onnx KWS engine. Logs
// the mic level, VAD state, and every KWS detection to logcat (tag WakeTest),
// and optionally dumps the raw (post-gain) mic PCM to a WAV file so it can be
// pulled off the device and replayed on the host for offline debugging.
//
// JNI entry points:
//   startTest(modelDir, keyword, vadModel, micGainDb, vadGate, wavPath)
//   stopTest()
//
// If vadModel is non-empty, a Silero VAD is loaded and (when vadGate=1) the
// KWS is only fed while the VAD reports speech, mirroring the engine's idle
// VAD-gated KWS. With vadGate=0 the KWS is always fed (to test the KWS engine
// in isolation). If wavPath is non-empty, post-gain mic PCM is appended to a
// 16k mono 16-bit WAV (header patched on stop) for offline replay.
#include <jni.h>

#include <android/log.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "audio_io.h"
#include "vad.h"
#include "wake_word.h"

#define LOG_TAG "WakeTest"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

using xzcli::AudioIO;
using xzcli::VadDetector;
using xzcli::WakeWordEngine;

constexpr int kSampleRate = 16000;
constexpr int kFrameSamples = 960;  // 60 ms

std::atomic<bool> g_running{false};
std::thread g_thread;

std::mutex g_mutex;
int g_mic_gain_db = 0;
bool g_vad_gate = false;  // 1: feed KWS only while VAD reports speech
std::string g_wav_path;
FILE* g_wav = nullptr;
size_t g_wav_samples = 0;
std::atomic<int64_t> g_frame_count{0};
std::atomic<int> g_level{0};       // 0-100 percent
std::atomic<int> g_last_level{0};  // level reported in the previous second

// Live VAD/KWS state, updated from the capture thread.
std::atomic<bool> g_vad_speaking{false};
std::atomic<int> g_kws_detected{0};

std::unique_ptr<AudioIO> g_audio;
std::unique_ptr<VadDetector> g_vad;
std::unique_ptr<WakeWordEngine> g_kws;

void CaptureCb(const int16_t* data, size_t samples) {
    if (!g_running.load()) {
        return;
    }
    g_frame_count++;

    // Apply the fixed mic gain (dB) exactly like the engine does (saturating).
    std::vector<int16_t> buf(data, data + samples);
    if (g_mic_gain_db > 0) {
        const double g = std::pow(10.0, g_mic_gain_db / 20.0);
        for (auto& s : buf) {
            int32_t v = static_cast<int32_t>(static_cast<double>(s) * g);
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            s = static_cast<int16_t>(v);
        }
    }

    // Level meter (0-100%).
    double sum_sq = 0.0;
    for (size_t i = 0; i < samples; i++) {
        const double v = static_cast<double>(buf[i]);
        sum_sq += v * v;
    }
    const double rms = std::sqrt(sum_sq / static_cast<double>(samples));
    const double db = 20.0 * std::log10((rms + 1e-9) / 32768.0);
    double pct = (db + 60.0) * (100.0 / 60.0);
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;
    g_level.store(static_cast<int>(pct + 0.5));

    // Optional raw mic dump (post-gain) for offline replay.
    if (g_wav != nullptr) {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::fwrite(buf.data(), sizeof(int16_t), buf.size(), g_wav);
        g_wav_samples += buf.size();
    }

    // VAD state.
    if (g_vad) {
        g_vad->Process(buf.data(), buf.size());
        g_vad_speaking.store(g_vad->speaking());
    }

    // Feed the KWS. With vadGate=1 and a VAD loaded, only feed while speech is
    // present (mirrors the engine's idle VAD-gated KWS). Otherwise feed always
    // so the KWS engine itself can be tested in isolation.
    if (g_kws) {
        if (!g_vad_gate || !g_vad || g_vad_speaking.load()) {
            g_kws->Feed(buf.data(), buf.size());
        }
    }
}

void OpenWav() {
    if (g_wav_path.empty() || g_wav != nullptr) {
        return;
    }
    g_wav = std::fopen(g_wav_path.c_str(), "wb");
    if (g_wav == nullptr) {
        LOGE("cannot open wav: %s", g_wav_path.c_str());
        return;
    }
    const uint8_t header[44] = {
        'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 16, 0, 0, 0, 1, 0, 1, 0,
        static_cast<uint8_t>(kSampleRate & 0xFF),
        static_cast<uint8_t>((kSampleRate >> 8) & 0xFF),
        static_cast<uint8_t>((kSampleRate >> 16) & 0xFF),
        static_cast<uint8_t>((kSampleRate >> 24) & 0xFF),
        0, 0, 0, 0,  // byte rate, patched on close
        2, 0, 16, 0,
        'd', 'a', 't', 'a', 0, 0, 0, 0,  // data size, patched on close
    };
    std::fwrite(header, 1, sizeof(header), g_wav);
    g_wav_samples = 0;
    LOGI("mic dump -> %s", g_wav_path.c_str());
}

void CloseWav() {
    if (g_wav == nullptr) {
        return;
    }
    std::fflush(g_wav);
    const uint32_t byte_rate = static_cast<uint32_t>(kSampleRate * 2u);
    const uint32_t data_size = static_cast<uint32_t>(g_wav_samples * 2u);
    std::fseek(g_wav, 28, SEEK_SET);
    std::fwrite(&byte_rate, 4, 1, g_wav);
    std::fseek(g_wav, 40, SEEK_SET);
    std::fwrite(&data_size, 4, 1, g_wav);
    std::fclose(g_wav);
    g_wav = nullptr;
    LOGI("wav closed (%zu samples)", g_wav_samples);
}

// Logs the mic level + VAD state once per second (from the main test loop).
void StatusLoop() {
    while (g_running.load()) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const int level = g_level.load();
        const bool vad = g_vad_speaking.load();
        if (level != g_last_level.load() || vad) {
            LOGI("mic=%d%% vad_speaking=%d frames=%lld", level, vad ? 1 : 0,
                 static_cast<long long>(g_frame_count.load()));
            g_last_level.store(level);
        }
    }
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_xiaozhi_waketest_MainActivity_startTest(JNIEnv* env, jclass,
                                                 jstring modelDir,
                                                 jstring keyword,
                                                 jstring vadModel,
                                                 jint micGainDb, jint vadGate,
                                                 jstring wavPath) {
    (void)env;
    if (g_running.load()) {
        LOGI("test already running");
        return;
    }
    const char* model_c = env->GetStringUTFChars(modelDir, nullptr);
    const char* keyword_c = env->GetStringUTFChars(keyword, nullptr);
    const char* vad_c = env->GetStringUTFChars(vadModel, nullptr);
    const char* wav_c = env->GetStringUTFChars(wavPath, nullptr);
    const std::string model_dir = model_c ? model_c : "";
    const std::string kw = keyword_c ? keyword_c : "你好小智";
    const std::string vad_path = vad_c ? vad_c : "";
    const std::string wav = wav_c ? wav_c : "";
    if (model_c) env->ReleaseStringUTFChars(modelDir, model_c);
    if (keyword_c) env->ReleaseStringUTFChars(keyword, keyword_c);
    if (vad_c) env->ReleaseStringUTFChars(vadModel, vad_c);
    if (wav_c) env->ReleaseStringUTFChars(wavPath, wav_c);

    g_mic_gain_db = static_cast<int>(micGainDb);
    g_vad_gate = (vadGate != 0);
    g_wav_path = wav;
    g_kws_detected.store(0);
    g_level.store(0);
    g_last_level.store(0);
    g_vad_speaking.store(false);
    g_frame_count.store(0);

    g_thread = std::thread([model_dir, kw, vad_path, vadGate]() {
        // KWS engine.
        g_kws = xzcli::WakeWordEngine::Create();
        if (g_kws == nullptr) {
            LOGE("no KWS engine");
            g_running.store(false);
            return;
        }
        g_kws->SetDetectedCallback([](const std::string& ww) {
            g_kws_detected++;
            LOGI(">>> WAKE WORD DETECTED: %s (total=%d)", ww.c_str(),
                 g_kws_detected.load());
        });
        if (!g_kws->Init(model_dir, kSampleRate, {kw})) {
            LOGE("KWS init failed: %s", model_dir.c_str());
            g_kws.reset();
            g_running.store(false);
            return;
        }
        LOGI("KWS ready: model=%s keyword=%s", model_dir.c_str(), kw.c_str());

        // Optional Silero VAD for the gate.
        if (!vad_path.empty()) {
            g_vad = std::make_unique<VadDetector>();
            g_vad->Init(vad_path, kSampleRate, 60);
            LOGI("VAD ready: %s (gate=%d)", vad_path.c_str(), vadGate ? 1 : 0);
        } else {
            LOGI("VAD disabled; KWS always fed (gate off)");
        }

        // Audio capture.
        g_audio = xzcli::CreateAudioIO();
        if (!g_audio || !g_audio->Init(kSampleRate, kFrameSamples)) {
            LOGE("audio init failed");
            g_running.store(false);
            return;
        }
        g_audio->SetCaptureCallback(&CaptureCb);
        if (!g_audio->Start()) {
            LOGE("audio start failed");
            g_running.store(false);
            return;
        }
        OpenWav();

        g_running.store(true);
        LOGI("=== WakeTest started: mic_gain=+%ddB vad_gate=%d keyword=%s ===",
             g_mic_gain_db, vadGate ? 1 : 0, kw.c_str());
        StatusLoop();

        g_audio->Stop();
        CloseWav();
        g_audio.reset();
        g_vad.reset();
        g_kws.reset();
        LOGI("=== WakeTest stopped (detected=%d, total frames=%lld) ===",
             g_kws_detected.load(), static_cast<long long>(g_frame_count.load()));
    });
    g_thread.detach();
}

JNIEXPORT void JNICALL
Java_com_xiaozhi_waketest_MainActivity_stopTest(JNIEnv* env, jclass) {
    (void)env;
    g_running.store(false);
}

}  // extern "C"
