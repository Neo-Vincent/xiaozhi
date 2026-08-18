#include "wifi.h"

#include <memory>

namespace xzcli {

std::unique_ptr<IWifi> CreateStubWifiController();
std::unique_ptr<IWifi> CreateJniWifiController();

// Factory: the Android APK build (XZ_USE_JNI_WIFI) links the JNI bridge (real
// WiFi via WifiManager); host/CLI builds get a stub that reports "not
// available".
std::unique_ptr<IWifi> CreateWifiController() {
#ifdef XZ_USE_JNI_WIFI
    return CreateJniWifiController();
#else
    return CreateStubWifiController();
#endif
}

}  // namespace xzcli
