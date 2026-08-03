#include "audio_io.h"

#if defined(XZ_USE_OPENSL_BACKEND)
#include "audio_io_opensl.h"
#else
#include "audio_io_alsa.h"
#endif

namespace xzcli {

std::unique_ptr<AudioIO> CreateAudioIO() {
#if defined(XZ_USE_OPENSL_BACKEND)
    return std::make_unique<OpenSlAudioIO>();
#else
    return std::make_unique<AlsaAudioIO>();
#endif
}

}  // namespace xzcli
