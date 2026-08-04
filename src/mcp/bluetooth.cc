#include "bluetooth.h"

#include <memory>

namespace xzcli {

std::unique_ptr<IBluetooth> CreateStubBluetoothController();
std::unique_ptr<IBluetooth> CreateJniBluetoothController();

// Factory: the Android APK build links the JNI bridge (real Bluetooth via
// BluetoothAdapter); host/CLI builds get a stub that reports "not available".
std::unique_ptr<IBluetooth> CreateBluetoothController() {
#ifdef __ANDROID__
    return CreateJniBluetoothController();
#else
    return CreateStubBluetoothController();
#endif
}

}  // namespace xzcli
