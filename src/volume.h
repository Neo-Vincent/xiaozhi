#ifndef XIAOZHI_CLI_VOLUME_H
#define XIAOZHI_CLI_VOLUME_H

#include <memory>

namespace xzcli {

// System-volume controller (dependency-injected, mirrors IBluetooth/IWifi).
// On the Android APK this drives the actual system volume (AudioManager MUSIC
// stream via the Java VolumeBridge), so the status-page slider, the volume.*
// MCP tools and the physical volume keys all adjust the real speaker volume.
// Host/CLI builds get a stub that reports "not available", and the engine
// falls back to the AudioIO software playback volume.
class IVolumeController {
public:
    virtual ~IVolumeController() = default;

    // True when this build has a working system-volume controller.
    virtual bool Available() const = 0;

    // Current system volume as a percentage (0-100). -1 when unavailable.
    virtual int Volume() const = 0;

    // Set the system volume (0-100). No-op when unavailable.
    virtual void SetVolume(int percent) = 0;
};

// Factory: JNI (Android APK) or stub (host/CLI). Ownership transfers to the
// caller.
std::unique_ptr<IVolumeController> CreateVolumeController();

}  // namespace xzcli

#endif  // XIAOZHI_CLI_VOLUME_H