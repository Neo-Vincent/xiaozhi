// JNI bridge between the native WiFi controller (AP provisioning mode + the
// config page's WiFi form) and the Java WifiBridge (which wraps WifiManager /
// ConnectivityManager). Compiled only for the Android APK build.
//
// Threading: web/MCP callbacks may run on arbitrary native threads, so every
// call attaches to the JavaVM as needed. The WifiBridge class reference is
// cached from WifiBridge.nativeInit() (invoked on a Java thread by the app),
// which gives it the correct class-loader context.
#include "wifi.h"

#include <jni.h>

#include <cstring>
#include <memory>
#include <mutex>
#include <string>

namespace {

JavaVM* g_wifi_vm = nullptr;
jclass g_wifi_bridge = nullptr;
std::mutex g_wifi_init_mutex;

JNIEnv* GetWifiEnv() {
    if (g_wifi_vm == nullptr) {
        return nullptr;
    }
    JNIEnv* env = nullptr;
    if (g_wifi_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    if (g_wifi_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        return nullptr;
    }
    return env;
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_xiaozhi_cli_WifiBridge_nativeInit(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_wifi_init_mutex);
    if (g_wifi_vm == nullptr) {
        env->GetJavaVM(&g_wifi_vm);
    }
    if (g_wifi_bridge == nullptr) {
        jclass c = env->FindClass("com/xiaozhi/cli/WifiBridge");
        if (c != nullptr) {
            g_wifi_bridge = static_cast<jclass>(env->NewGlobalRef(c));
            env->DeleteLocalRef(c);
        }
    }
}

namespace xzcli {

namespace {

class JniWifi : public IWifi {
public:
    bool Available() const override { return g_wifi_bridge != nullptr; }

    bool CallBool(const char* method, const char* sig) const {
        JNIEnv* env = GetWifiEnv();
        if (env == nullptr || g_wifi_bridge == nullptr) return false;
        jmethodID m = env->GetStaticMethodID(g_wifi_bridge, method, sig);
        if (m == nullptr) return false;
        return env->CallStaticBooleanMethod(g_wifi_bridge, m) == JNI_TRUE;
    }

    bool CallBoolS(const char* method, const char* sig, const std::string& arg) const {
        JNIEnv* env = GetWifiEnv();
        if (env == nullptr || g_wifi_bridge == nullptr) return false;
        jmethodID m = env->GetStaticMethodID(g_wifi_bridge, method, sig);
        if (m == nullptr) return false;
        jstring jarg = env->NewStringUTF(arg.c_str());
        jboolean r = env->CallStaticBooleanMethod(g_wifi_bridge, m, jarg);
        env->DeleteLocalRef(jarg);
        return r == JNI_TRUE;
    }

    std::string CallString(const char* method, const char* sig) const {
        JNIEnv* env = GetWifiEnv();
        if (env == nullptr || g_wifi_bridge == nullptr) return "";
        jmethodID m = env->GetStaticMethodID(g_wifi_bridge, method, sig);
        if (m == nullptr) return "";
        jstring s = static_cast<jstring>(env->CallStaticObjectMethod(g_wifi_bridge, m));
        if (s == nullptr) return "";
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        return out;
    }

    std::string CallStringInt(const char* method, const char* sig, int arg) const {
        JNIEnv* env = GetWifiEnv();
        if (env == nullptr || g_wifi_bridge == nullptr) return "";
        jmethodID m = env->GetStaticMethodID(g_wifi_bridge, method, sig);
        if (m == nullptr) return "";
        jstring s = static_cast<jstring>(env->CallStaticObjectMethod(g_wifi_bridge, m, arg));
        if (s == nullptr) return "";
        const char* c = env->GetStringUTFChars(s, nullptr);
        std::string out = c ? c : "";
        env->ReleaseStringUTFChars(s, c);
        env->DeleteLocalRef(s);
        return out;
    }

    std::string CallStringSSB(const char* method, const std::string& a,
                              const std::string& b, bool c) const {
        JNIEnv* env = GetWifiEnv();
        if (env == nullptr || g_wifi_bridge == nullptr) return "无 WiFi";
        jmethodID m = env->GetStaticMethodID(
            g_wifi_bridge, method, "(Ljava/lang/String;Ljava/lang/String;Z)Ljava/lang/String;");
        if (m == nullptr) return "无 WiFi";
        jstring ja = env->NewStringUTF(a.c_str());
        jstring jb = env->NewStringUTF(b.c_str());
        jstring s = static_cast<jstring>(
            env->CallStaticObjectMethod(g_wifi_bridge, m, ja, jb, c ? JNI_TRUE : JNI_FALSE));
        env->DeleteLocalRef(ja);
        env->DeleteLocalRef(jb);
        if (s == nullptr) return "无 WiFi";
        const char* cc = env->GetStringUTFChars(s, nullptr);
        std::string out = cc ? cc : "";
        env->ReleaseStringUTFChars(s, cc);
        env->DeleteLocalRef(s);
        return out;
    }

    bool EnableAp(const std::string& ssid) override {
        return CallBoolS("enableAp", "(Ljava/lang/String;)Z", ssid);
    }
    bool DisableAp() override { return CallBool("disableAp", "()Z"); }
    bool IsApEnabled() const override { return CallBool("apEnabled", "()Z"); }
    std::string ApIp() const override { return CallString("apIp", "()Ljava/lang/String;"); }
    bool HasConfiguredNetworks() const override {
        return CallBool("hasConfiguredNetworks", "()Z");
    }
    std::string StartConnect(const std::string& ssid, const std::string& password,
                             bool hidden) override {
        return CallStringSSB("startConnect", ssid, password, hidden);
    }
    std::string StatusJson() const override {
        return CallString("statusJson", "()Ljava/lang/String;");
    }
    std::string ScanJson(int timeout_ms) override {
        return CallStringInt("scanJson", "(I)Ljava/lang/String;", timeout_ms);
    }
};

}  // namespace

std::unique_ptr<IWifi> CreateJniWifiController() {
    return std::make_unique<JniWifi>();
}

}  // namespace xzcli
