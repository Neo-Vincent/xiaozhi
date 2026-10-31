#include "prompt.h"

#include <chrono>
#include <cstring>
#include <memory>

#include "log.h"

namespace xzcli {

namespace {
// After all PCM has been pushed to the output device, wait this long before
// firing the done callback so the speaker actually finishes the prompt's tail.
// The app starts streaming the mic right after the callback, and a late echo of
// the prompt would otherwise be picked up by the server's ASR. Covers the
// app-rate pending buffer (~6 frames = 360 ms at 60 ms frames).
constexpr int kPromptTailMs = 300;

uint16_t ReadU16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
uint32_t ReadU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
}  // namespace

PromptPlayer::PromptPlayer(AudioIO* audio) : audio_(audio) {}

PromptPlayer::~PromptPlayer() {
    Cancel();
    if (thread_.joinable()) {
        thread_.join();
    }
}

void PromptPlayer::SetDoneCallback(DoneCallback cb) {
    done_cb_ = std::move(cb);
}

void PromptPlayer::SetAecRenderCallback(AecRenderCallback cb) {
    aec_cb_ = std::move(cb);
}

bool PromptPlayer::Playing() const {
    return playing_.load();
}

void PromptPlayer::Cancel() {
    // Can't unblock a thread blocked inside AudioIO::Play (it waits for the
    // device to drain). For short prompts this is acceptable - the caller only
    // cancels on disconnect/shutdown, and the done callback still fires.
    cancel_.store(true);
}

bool PromptPlayer::Play(const std::string& file, const std::string& slot) {
    if (audio_ == nullptr) {
        XZ_LOGW("[prompt] no audio device; skipping prompt %s", file.c_str());
        return false;
    }
    // Join a previous prompt thread before starting a new one: std::thread's
    // move-assignment aborts (std::terminate) when the target is still
    // joinable, so playing over a finished-but-unjoined prompt would crash the
    // device on the second wake. Prompts are short (< 1 s) and Play() is only
    // called from the event-loop thread, so the join is brief and simply
    // serializes back-to-back prompts (e.g. repeated wakes while disconnected).
    if (thread_.joinable()) {
        thread_.join();
    }
    cancel_.store(false);
    playing_.store(true);
    thread_ = std::thread(&PromptPlayer::Run, this, file, slot);
    return true;
}

// Parse a RIFF/WAVE container into a 16k mono 16-bit PCM buffer.
bool PromptPlayer::LoadWav(const std::string& path, std::vector<int16_t>& pcm, int& rate) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        XZ_LOGW("[prompt] cannot open %s", path.c_str());
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 12) {
        fclose(f);
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    if (fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        fclose(f);
        return false;
    }
    fclose(f);
    if (std::memcmp(buf.data(), "RIFF", 4) != 0 || std::memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        return false;
    }
    size_t off = 12;
    const uint8_t* fmt = nullptr;
    const uint8_t* data = nullptr;
    uint32_t data_size = 0;
    while (off + 8 <= buf.size()) {
        const char* id = reinterpret_cast<const char*>(buf.data() + off);
        uint32_t chunk_size = ReadU32(buf.data() + off + 4);
        size_t body = off + 8;
        if (body + chunk_size > buf.size()) {
            chunk_size = static_cast<uint32_t>(buf.size() - body);  // tolerate truncated tail
        }
        if (std::memcmp(id, "fmt ", 4) == 0) {
            fmt = buf.data() + body;
        } else if (std::memcmp(id, "data", 4) == 0) {
            data = buf.data() + body;
            data_size = chunk_size;
        }
        off = body + chunk_size + (chunk_size & 1);
    }
    if (fmt == nullptr || data == nullptr) {
        return false;
    }
    if (ReadU16(fmt) != 1) {  // only uncompressed PCM
        return false;
    }
    if (ReadU16(fmt + 2) != 1) {  // mono only
        return false;
    }
    rate = static_cast<int>(ReadU32(fmt + 4));
    if (ReadU16(fmt + 14) != 16) {  // 16-bit only
        return false;
    }
    // Copy via memcpy: the data chunk offset may be unaligned (odd-sized chunk
    // bodies shift the following chunk), so avoid casting buf to int16_t*.
    const size_t n = data_size / 2;
    pcm.resize(n);
    if (n > 0) {
        std::memcpy(pcm.data(), data, n * sizeof(int16_t));
    }
    return true;
}

void PromptPlayer::Run(const std::string& file, const std::string& slot) {
    std::vector<int16_t> pcm;
    int rate = 0;
    if (!LoadWav(file, pcm, rate)) {
        XZ_LOGW("[prompt] failed to load %s (skipping)", file.c_str());
        playing_.store(false);
        if (done_cb_) done_cb_(slot);
        return;
    }
    if (rate != audio_->sample_rate()) {
        XZ_LOGW("[prompt] %s is %d Hz, app runs at %d Hz (skipping)", file.c_str(), rate,
                audio_->sample_rate());
        playing_.store(false);
        if (done_cb_) done_cb_(slot);
        return;
    }
    XZ_LOGI("[prompt] playing %s (%zu samples, slot=%s)", file.c_str(), pcm.size(),
            slot.c_str());
    // Feed in frame-sized chunks. AudioIO::Play blocks while the device-paced
    // buffer is full, so the wall-clock time naturally matches the audio length
    // (no software sleep timing = no drift).
    const size_t frame = audio_->frame_samples();
    for (size_t off = 0; off < pcm.size() && !cancel_.load(); off += frame) {
        const size_t n = (frame > 0 && off + frame <= pcm.size()) ? frame : pcm.size() - off;
        // Play first, then push the AEC render reference, matching the TTS path
        // (App::OnIncomingAudio): Play() blocks until the device accepts the
        // chunk, so the reference enters the delay line at the same point in the
        // playback pipeline. Pushing before Play made the reference early by the
        // blocking time (~one chunk) and measurably hurt prompt echo
        // cancellation on the R1.
        audio_->Play(pcm.data() + off, n);
        if (aec_cb_) {
            aec_cb_(pcm.data() + off, n);
        }
    }
    // Let the tail drain off the speaker before signalling completion.
    std::this_thread::sleep_for(std::chrono::milliseconds(kPromptTailMs));
    playing_.store(false);
    if (done_cb_) {
        done_cb_(slot);
    }
}

}  // namespace xzcli
