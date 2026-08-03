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
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#include "app.h"
#include "config.h"
#include "http_server.h"

namespace {

std::atomic<bool> g_running{false};
std::thread g_thread;
std::mutex g_mutex;
xzcli::App* g_app = nullptr;
std::string g_config_path;

void EngineMain(std::string config_path, int http_port) {
    xzcli::Config cfg;
    cfg.config_path = config_path;
    cfg.http_port = http_port;
    cfg.use_keyboard = false;  // embedded in an Android app; no console
    // R1 defaults: 4-mic array (card 1) capture, AK7755 speaker (card 2) output.
    cfg.input_device = "plughw:1,0";
    cfg.output_device = "plughw:2,0";
    // Load persisted config if present; fall back to defaults.
    xzcli::LoadConfigFile(config_path, cfg);
    if (cfg.client_id.empty()) {
        cfg.client_id = "00000000-0000-0000-0000-000000000000";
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

}  // extern "C"
