// Fallback wake-word factory used when the build has no sherpa-onnx KWS
// (XZ_BUILD_WAKE_WORD=OFF), e.g. the ReSpeaker Core v2 port. Returns nullptr so
// App::StartWakeWord() leaves wake_word_ null; the engine then relies on the
// VAD-trigger wake (see Config::vad_trigger) or a key/HTTP trigger.
#include "wake_word.h"

namespace xzcli {

std::unique_ptr<WakeWordEngine> WakeWordEngine::Create() {
    return nullptr;
}

}  // namespace xzcli