#include "volume.h"

#include <memory>

namespace xzcli {

// Stub controller used on non-Android builds (Linux CLI / debug binaries).
// Reports "not available" so the engine falls back to the AudioIO software
// playback volume (there is no system volume without a Java/AudioManager
// context).
class StubVolume : public IVolumeController {
public:
    bool Available() const override { return false; }
    int Volume() const override { return -1; }
    void SetVolume(int percent) override { (void)percent; }
};

std::unique_ptr<IVolumeController> CreateStubVolumeController() {
    return std::make_unique<StubVolume>();
}

}  // namespace xzcli