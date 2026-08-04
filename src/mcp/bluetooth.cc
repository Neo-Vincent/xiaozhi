#include "bluetooth.h"

#include <memory>

namespace xzcli {

std::unique_ptr<IBluetooth> CreateStubBluetoothController();
std::unique_ptr<IBluetooth> CreateJniBluetoothController();

// Factory: the Android APK build (XZ_USE_JNI_BLUETOOTH) links the JNI bridge
// (real Bluetooth via BluetoothAdapter); host/CLI builds get a stub that
// reports "not available".
std::unique_ptr<IBluetooth> CreateBluetoothController() {
#ifdef XZ_USE_JNI_BLUETOOTH
    return CreateJniBluetoothController();
#else
    return CreateStubBluetoothController();
#endif
}

}  // namespace xzcli
