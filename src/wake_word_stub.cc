// Fallback wake-word factory used when the build has no MNN KWS
// (XZ_USE_MNN_KWS=OFF), e.g. a VAD-trigger-only build. Returns nullptr so
// App::StartWakeWord() leaves wake_word_ null; the engine then relies on the
// VAD-trigger wake (see Config::vad_trigger) or a key/HTTP trigger.
#include "wake_word.h"

namespace xzcli {

std::unique_ptr<WakeWordEngine> WakeWordEngine::Create() {
    return nullptr;
}

}  // namespace xzcli