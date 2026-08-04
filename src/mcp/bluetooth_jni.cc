// JNI bridge between the native MCP Bluetooth tools and the Java
// BluetoothBridge (which wraps BluetoothAdapter / BluetoothDevice). Compiled
// only for the Android APK build.
//
// Threading: MCP tool callbacks may run on arbitrary native threads (the
// WebSocket poll thread), so every call attaches to the JavaVM as needed. The
// BluetoothBridge class reference is cached from BluetoothBridge.nativeInit()
// (invoked on a Java thread by the app), which gives it the correct
// class-loader context.
#include "bluetooth.h"

#include <jni.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <string>

namespace {

JavaVM* g_vm = nullptr;
jclass g_bridge = nullptr;
std::mutex g_init_mutex;

JNIEnv* GetEnv() {
    if (g_vm == nullptr) {
        return nullptr;
    }
    JNIEnv* env = nullptr;
    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    if (g_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        return nullptr;
    }
    return env;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_xiaozhi_cli_BluetoothBridge_nativeInit(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_init_mutex);
    if (g_vm == nullptr) {
        env->GetJavaVM(&g_vm);
    }
    if (g_bridge == nullptr) {
        jclass c = env->FindClass("com/xiaozhi/cli/BluetoothBridge");
        if (c != nullptr) {
            g_bridge = static_cast<jclass>(env->NewGlobalRef(c));
            env->DeleteLocalRef(c);
        }
    }
}

// Captured when the library is loaded by the app so GetEnv() can attach the
// engine's native threads later.
JNIEXPORT jint JNI_OnLoad(JavaVM* vm, void*) {
    g_vm = vm;
    return JNI_VERSION_1_6;
}

namespace xzcli {

namespace {

class JniBluetooth : public IBluetooth {
public:
    bool Available() const override { return g_bridge != nullptr; }

    bool IsEnabled() const override {
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return false;
        jmethodID m = env->GetStaticMethodID(g_bridge, "enabled", "()Z");
        if (m == nullptr) return false;
        return env->CallStaticBooleanMethod(g_bridge, m) == JNI_TRUE;
    }

    bool Enable() override {
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return false;
        jmethodID m = env->GetStaticMethodID(g_bridge, "enable", "()Z");
        if (m == nullptr) return false;
        return env->CallStaticBooleanMethod(g_bridge, m) == JNI_TRUE;
    }

    bool Disable() override {
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return false;
        jmethodID m = env->GetStaticMethodID(g_bridge, "disable", "()Z");
        if (m == nullptr) return false;
        return env->CallStaticBooleanMethod(g_bridge, m) == JNI_TRUE;
    }

    bool SetDiscoverable(int timeout_seconds) override {
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return false;
        jmethodID m = env->GetStaticMethodID(g_bridge, "setDiscoverable", "(I)Z");
        if (m == nullptr) return false;
        return env->CallStaticBooleanMethod(g_bridge, m, timeout_seconds) == JNI_TRUE;
    }

    std::string CallString(const char* method, const char* sig) const {
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return "{\"available\":false}";
        jmethodID m = env->GetStaticMethodID(g_bridge, method, sig);
        if (m == nullptr) return "{\"available\":false}";
        jstring s = static_cast<jstring>(env->CallStaticObjectMethod(g_bridge, m));
        if (s == nullptr) return "{\"available\":false}";
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        return out;
    }

    std::string CallString(const char* method, const char* sig, const std::string& arg) const {
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return "{\"available\":false}";
        jmethodID m = env->GetStaticMethodID(g_bridge, method, sig);
        if (m == nullptr) return "{\"available\":false}";
        jstring jarg = env->NewStringUTF(arg.c_str());
        jstring s = static_cast<jstring>(env->CallStaticObjectMethod(g_bridge, m, jarg));
        env->DeleteLocalRef(jarg);
        if (s == nullptr) return "{\"available\":false}";
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        return out;
    }

    std::string StatusJson() const override {
        return CallString("statusJson", "()Ljava/lang/String;");
    }

    std::string ScanJson(int timeout_ms) override {
        char sig[64];
        std::snprintf(sig, sizeof(sig), "(I)Ljava/lang/String;");
        JNIEnv* env = GetEnv();
        if (env == nullptr || g_bridge == nullptr) return "{\"available\":false}";
        jmethodID m = env->GetStaticMethodID(g_bridge, "scanJson", sig);
        if (m == nullptr) return "{\"available\":false}";
        jstring s = static_cast<jstring>(env->CallStaticObjectMethod(g_bridge, m, timeout_ms));
        if (s == nullptr) return "{\"available\":false}";
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        return out;
    }

    std::string Pair(const std::string& mac) override {
        return CallString("pair", "(Ljava/lang/String;)Ljava/lang/String;", mac);
    }

    std::string Unpair(const std::string& mac) override {
        return CallString("unpair", "(Ljava/lang/String;)Ljava/lang/String;", mac);
    }

    std::string Disconnect(const std::string& mac) override {
        return CallString("disconnect", "(Ljava/lang/String;)Ljava/lang/String;", mac);
    }
};

}  // namespace

std::unique_ptr<IBluetooth> CreateJniBluetoothController() {
    return std::make_unique<JniBluetooth>();
}

}  // namespace xzcli
