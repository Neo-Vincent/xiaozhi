#include "volume.h"

#include <memory>

namespace xzcli {

std::unique_ptr<IVolumeController> CreateStubVolumeController();
std::unique_ptr<IVolumeController> CreateJniVolumeController();

// Factory: the Android APK build (XZ_USE_JNI_VOLUME) links the JNI bridge (real
// system volume via AudioManager); host/CLI builds get a stub that reports
// "not available" (the engine then uses the AudioIO software volume).
std::unique_ptr<IVolumeController> CreateVolumeController() {
#ifdef XZ_USE_JNI_VOLUME
    return CreateJniVolumeController();
#else
    return CreateStubVolumeController();
#endif
}

}  // namespace xzcli