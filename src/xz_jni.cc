// JNI bridge so the xiaozhi engine can be embedded in an Android app.
//
// Exposed to Java:
//   static native void start(String configPath, int httpPort);
//   static native void stop();
//   static native boolean isRunning();
//
// The engine runs on a dedicated native thread; start() returns immediately.
// The config file path and HTTP port let the app drive the web UI.
#include <jni.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "app.h"
#include "config.h"
#include "http_server.h"
#include "key_monitor.h"

namespace {

std::atomic<bool> g_running{false};
std::thread g_thread;
std::mutex g_mutex;
xzcli::App* g_app = nullptr;
std::string g_config_path;

// Standalone key-event sink: the app's foreground activity reports framework
// KeyEvents here (JNI), and the running engine's HTTP status page reads them.
xzcli::KeyMonitor g_key_monitor;

void EngineMain(std::string config_path, int http_port) {
    xzcli::Config cfg;
    cfg.config_path = config_path;
    cfg.http_port = http_port;
    cfg.use_keyboard = false;  // embedded in an Android app; no console
    // OpenSL ES uses the system audio HAL: device names are ignored, and the
    // playback rate is 44.1 kHz so MP3 music is played at its native rate.
    // (TTS at 16 kHz is resampled to 44.1 kHz by the backend.)
    cfg.playback_rate = 44100;
    // Load persisted config if present; fall back to defaults.
    xzcli::LoadConfigFile(config_path, cfg);
    if (cfg.client_id.empty()) {
        cfg.client_id = "00000000-0000-0000-0000-000000000000";
    }
    // The bundled default config has no device_id; fill it from the MAC like
    // the CLI does, so the hello handshake has a stable device identifier.
    if (cfg.device_id.empty()) {
        FILE* f = fopen("/sys/class/net/wlan0/address", "r");
        if (f == nullptr) {
            f = fopen("/sys/class/net/eth0/address", "r");
        }
        if (f != nullptr) {
            char mac[32] = {0};
            if (fgets(mac, sizeof(mac), f)) {
                std::string m = mac;
                while (!m.empty() && (m.back() == '\n' || m.back() == ' ')) {
                    m.pop_back();
                }
                cfg.device_id = m;
            }
            fclose(f);
        }
        if (cfg.device_id.empty()) {
            cfg.device_id = "00:00:00:00:00:00";
        }
    }
    // The neural VAD model and wake-word KWS model ship inside the app's data
    // directory (not user-configurable). The config file is <files>/config.json,
    // so they live next to it under models/. The device-side wake prompts
    // ("在的" / "网络正在连接") are packaged under <files>/prompts/.
    {
        std::string dir = config_path;
        size_t slash = dir.find_last_of('/');
        if (slash != std::string::npos) {
            dir = dir.substr(0, slash);
        }
        cfg.vad_model = dir + "/models/silero_vad.onnx";
        cfg.wake_word_model = dir + "/models/sherpa-onnx-kws-zipformer-wenetspeech-3.3M-2024-01-01";
        cfg.prompt_dir = dir + "/prompts";
    }
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_app = new xzcli::App(cfg);
    }
    int rc = g_app->Run();
    (void)rc;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        delete g_app;
        g_app = nullptr;
    }
    g_running = false;
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_xiaozhi_cli_XzNative_start(JNIEnv* env, jclass, jstring jpath, jint http_port) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_running) {
        return;  // already running
    }
    const char* path = env->GetStringUTFChars(jpath, nullptr);
    g_config_path = path ? path : "";
    if (path) env->ReleaseStringUTFChars(jpath, path);

    g_running = true;
    g_thread = std::thread(EngineMain, g_config_path, static_cast<int>(http_port));
    g_thread.detach();
}

JNIEXPORT void JNICALL
Java_com_xiaozhi_cli_XzNative_stop(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (g_app != nullptr) {
        g_app->RequestStop();
    }
}

JNIEXPORT jboolean JNICALL
Java_com_xiaozhi_cli_XzNative_isRunning(JNIEnv*, jclass) {
    return g_running ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_xiaozhi_cli_XzNative_reportKeyEvent(JNIEnv*, jclass, jint key_code,
                                             jint scan_code, jint action,
                                             jlong time_ms) {
    // Forward to the running engine so the /status page can show it. If the
    // engine is not running, drop it (the standalone monitor keeps nothing).
    xzcli::App* app = xzcli::App::Current();
    if (app != nullptr) {
        app->ReportKeyEvent(key_code, scan_code, action, static_cast<int64_t>(time_ms));
    }
}

}  // extern "C"
