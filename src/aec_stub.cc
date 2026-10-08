// Stub WebRTC AudioProcessing (AEC3/NS) implementation used when the build is
// configured with XZ_USE_WEBRTC_APM=OFF — e.g. the ReSpeaker Core v2 port,
// where librespeaker's VEP node performs AEC/NS/BF on the device and the app
// runs with use_aec/use_ns disabled. Init() returns false so App::InitAudio()
// leaves aec_ as null and every AEC code path is skipped.
#include "aec.h"

namespace xzcli {

Aec::Aec() = default;
Aec::~Aec() = default;

bool Aec::Init(int sample_rate, int frame_duration_ms, bool enable_aec) {
    (void)sample_rate;
    (void)frame_duration_ms;
    (void)enable_aec;
    return false;
}

void Aec::ProcessRender(const int16_t* data, size_t samples) {
    (void)data;
    (void)samples;
}

void Aec::ProcessCapture(int16_t* data, size_t samples) {
    (void)data;
    (void)samples;
}

void Aec::Reset() {}

}  // namespace xzcli