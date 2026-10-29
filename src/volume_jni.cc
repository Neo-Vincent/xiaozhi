// JNI bridge between the native system-volume controller and the Java
// VolumeBridge (which wraps AudioManager). Compiled only for the Android APK
// build. The user-facing volume (status-page slider, volume.* MCP tools,
// physical volume keys) maps onto the Android MUSIC stream volume, so it is the
// actual speaker volume instead of the device's internal software scaling.
//
// Threading: web/MCP/key callbacks may run on arbitrary native threads, so
// every call attaches to the JavaVM as needed. The VolumeBridge class reference
// is cached from VolumeBridge.nativeInit() (invoked on a Java thread by the
// app), which gives it the correct class-loader context.
#include "volume.h"

#include <jni.h>

#include <atomic>
#include <memory>
#include <mutex>

namespace {

JavaVM* g_vol_vm = nullptr;
jclass g_vol_bridge = nullptr;
std::mutex g_vol_init_mutex;
// Resolved once in nativeInit() (on a Java thread with the app's class loader)
// and cached: resolving a method ID on every call is surprisingly expensive on
// ART (JNI::GetStaticMethodID takes the class linker lock; concurrent capture /
// HTTP callers were seen waiting there on the R1) and this used to be on the
// per-10 ms AEC render path.
std::atomic<jmethodID> g_vol_get{nullptr};
std::atomic<jmethodID> g_vol_set{nullptr};

JNIEnv* GetVolEnv() {
    if (g_vol_vm == nullptr) {
        return nullptr;
    }
    JNIEnv* env = nullptr;
    if (g_vol_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
        return env;
    }
    if (g_vol_vm->AttachCurrentThread(&env, nullptr) != JNI_OK) {
        return nullptr;
    }
    return env;
}

// Clear a pending Java exception so the next JNI call is well-defined.
void ClearJavaException(JNIEnv* env) {
    if (env != nullptr && env->ExceptionCheck()) {
        env->ExceptionClear();
    }
}

}  // namespace

extern "C" JNIEXPORT void JNICALL
Java_com_xiaozhi_cli_VolumeBridge_nativeInit(JNIEnv* env, jclass) {
    std::lock_guard<std::mutex> lock(g_vol_init_mutex);
    if (g_vol_vm == nullptr) {
        env->GetJavaVM(&g_vol_vm);
    }
    if (g_vol_bridge == nullptr) {
        jclass c = env->FindClass("com/xiaozhi/cli/VolumeBridge");
        if (c != nullptr) {
            g_vol_bridge = static_cast<jclass>(env->NewGlobalRef(c));
            env->DeleteLocalRef(c);
        }
    }
    if (g_vol_bridge != nullptr) {
        if (g_vol_get.load() == nullptr) {
            g_vol_get.store(env->GetStaticMethodID(g_vol_bridge, "volume", "()I"));
            ClearJavaException(env);
        }
        if (g_vol_set.load() == nullptr) {
            g_vol_set.store(env->GetStaticMethodID(g_vol_bridge, "setVolume", "(I)V"));
            ClearJavaException(env);
        }
    }
}

namespace xzcli {

namespace {

class JniVolume : public IVolumeController {
public:
    bool Available() const override { return g_vol_bridge != nullptr; }

    int Volume() const override {
        JNIEnv* env = GetVolEnv();
        if (env == nullptr || g_vol_bridge == nullptr) return -1;
        jmethodID m = g_vol_get.load();
        if (m == nullptr) {
            m = env->GetStaticMethodID(g_vol_bridge, "volume", "()I");
            if (m == nullptr) {
                ClearJavaException(env);
                return -1;
            }
            g_vol_get.store(m);
        }
        jint v = env->CallStaticIntMethod(g_vol_bridge, m);
        ClearJavaException(env);
        return static_cast<int>(v);
    }

    void SetVolume(int percent) override {
        JNIEnv* env = GetVolEnv();
        if (env == nullptr || g_vol_bridge == nullptr) return;
        jmethodID m = g_vol_set.load();
        if (m == nullptr) {
            m = env->GetStaticMethodID(g_vol_bridge, "setVolume", "(I)V");
            if (m == nullptr) {
                ClearJavaException(env);
                return;
            }
            g_vol_set.store(m);
        }
        env->CallStaticVoidMethod(g_vol_bridge, m, static_cast<jint>(percent));
        ClearJavaException(env);
    }
};

}  // namespace

std::unique_ptr<IVolumeController> CreateJniVolumeController() {
    return std::make_unique<JniVolume>();
}

}  // namespace xzcli