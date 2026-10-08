#include "audio_io.h"

#if defined(XZ_USE_RESPEAKER_BACKEND)
#include "audio_io_respeaker.h"
#elif defined(XZ_USE_OPENSL_BACKEND)
#include "audio_io_opensl.h"
#endif

namespace xzcli {

namespace {
// Host/Linux builds without a dedicated backend have no real audio device;
// provide a null backend so the app runs headless (protocol/MCP debugging).
#if !defined(XZ_USE_RESPEAKER_BACKEND) && !defined(XZ_USE_OPENSL_BACKEND)
class NullAudioIO : public AudioIO {
public:
    bool Init(int sample_rate, size_t frame_samples) override {
        sample_rate_ = sample_rate;
        frame_samples_ = frame_samples;
        return true;
    }
    void SetCaptureCallback(CaptureCallback) override {}
    bool Start() override { return true; }
    void Stop() override {}
    bool Play(const int16_t*, size_t) override { return true; }
    void FlushPlayback() override {}
    void SetDevices(const std::string&, const std::string&) override {}
};
#endif
}  // namespace

std::unique_ptr<AudioIO> CreateAudioIO() {
#if defined(XZ_USE_RESPEAKER_BACKEND)
    return std::make_unique<RespeakerAudioIO>();
#elif defined(XZ_USE_OPENSL_BACKEND)
    return std::make_unique<OpenSlAudioIO>();
#else
    return std::make_unique<NullAudioIO>();
#endif
}

}  // namespace xzcli