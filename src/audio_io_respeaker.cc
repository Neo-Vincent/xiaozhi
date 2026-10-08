#include "audio_io_respeaker.h"

#if defined(XZ_USE_RESPEAKER_BACKEND)

#include <alsa/asoundlib.h>

#include <algorithm>
#include <cstdio>
#include <vector>

// librespeaker SDK (headers live in /usr/include/respeaker on ReSpeaker).
#include <chain_nodes/pulse_collector_node.h>
#include <chain_nodes/selector_node.h>
#include <chain_nodes/vep_aec_beamforming_node.h>
#include <respeaker.h>

namespace xzcli {

namespace {
constexpr const char* kDefaultCaptureSource =
    "alsa_input.platform-sound_0.seeed-8ch";
constexpr const char* kDefaultPlaybackDevice = "default";
// The SDK's collector resamples 48 kHz -> 16 kHz and emits 8 ms blocks; asking
// for 60 ms yields ~64 ms of mono PCM per block.
constexpr int kListenWindowMs = 60;
constexpr int kVepRefChannel = 6;  // ReSpeaker Core v2 hardware loopback (ch 6)
}  // namespace

RespeakerAudioIO::RespeakerAudioIO() = default;

RespeakerAudioIO::~RespeakerAudioIO() {
    Stop();
    if (selector_) delete static_cast<respeaker::SelectorNode*>(selector_);
    if (vep_) delete static_cast<respeaker::VepAecBeamformingNode*>(vep_);
    if (collector_) delete static_cast<respeaker::PulseCollectorNode*>(collector_);
    if (rs_) delete static_cast<respeaker::ReSpeaker*>(rs_);
}

void RespeakerAudioIO::SetCaptureCallback(CaptureCallback cb) {
    capture_cb_ = std::move(cb);
}

void RespeakerAudioIO::SetDevices(const std::string& capture,
                                  const std::string& playback) {
    if (!capture.empty()) capture_device_ = capture;
    if (!playback.empty()) playback_device_ = playback;
}

void RespeakerAudioIO::SetVolume(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    volume_.store(percent);
}

bool RespeakerAudioIO::BuildChain() {
    auto* rs = respeaker::ReSpeaker::Create(respeaker::ERROR_LOG_LEVEL);
    if (rs == nullptr) {
        fprintf(stderr, "[audio] librespeaker ReSpeaker::Create failed\n");
        return false;
    }
    auto* head = respeaker::PulseCollectorNode::Create_48Kto16K(
        capture_device_, /*block_len_ms=*/8, /*output_interleaved=*/false);
    auto* vep = respeaker::VepAecBeamformingNode::Create(
        respeaker::CIRCULAR_6MIC_7BEAM, /*is_single_beam_output=*/true,
        kVepRefChannel);
    auto* sel = respeaker::SelectorNode::Create(std::vector<int>{0},
                                                /*output_interleaved=*/false);
    if (head == nullptr || vep == nullptr || sel == nullptr) {
        fprintf(stderr, "[audio] librespeaker node creation failed\n");
        delete head;
        delete vep;
        delete sel;
        delete rs;
        return false;
    }
    // Order matters: register the head first, then link down the chain.
    rs->RegisterChainByHead(head);
    vep->Uplink(head);
    sel->Uplink(vep);
    rs->RegisterOutputNode(sel);

    rs_ = rs;
    collector_ = head;
    vep_ = vep;
    selector_ = sel;
    fprintf(stderr, "[audio] ReSpeaker chain: %s -> VEP(AEC/BF, ref=%d) -> beam\n",
            capture_device_.c_str(), kVepRefChannel);
    return true;
}

bool RespeakerAudioIO::Init(int sample_rate, size_t frame_samples) {
    sample_rate_ = sample_rate;
    frame_samples_ = frame_samples;
    if (capture_device_.empty()) capture_device_ = kDefaultCaptureSource;
    if (playback_device_.empty()) playback_device_ = kDefaultPlaybackDevice;

    if (!BuildChain()) return false;
    if (!OpenPlayback()) {
        fprintf(stderr, "[audio] ALSA playback open failed (%s)\n",
                playback_device_.c_str());
        return false;
    }
    return true;
}

bool RespeakerAudioIO::OpenPlayback() {
    snd_pcm_t* pcm = nullptr;
    int err = snd_pcm_open(&pcm, playback_device_.c_str(),
                           SND_PCM_STREAM_PLAYBACK, 0);
    if (err < 0) {
        fprintf(stderr, "[audio] snd_pcm_open(%s): %s\n", playback_device_.c_str(),
                snd_strerror(err));
        return false;
    }
    snd_pcm_hw_params_t* hw = nullptr;
    snd_pcm_hw_params_alloca(&hw);
    snd_pcm_hw_params_any(pcm, hw);
    snd_pcm_hw_params_set_access(pcm, hw, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(pcm, hw, SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(pcm, hw, 1);
    unsigned int rate = static_cast<unsigned int>(sample_rate_);
    snd_pcm_hw_params_set_rate_near(pcm, hw, &rate, nullptr);
    play_rate_ = static_cast<int>(rate);
    snd_pcm_uframes_t period = static_cast<snd_pcm_uframes_t>(play_rate_ / 50);
    snd_pcm_hw_params_set_period_size_near(pcm, hw, &period, nullptr);
    snd_pcm_uframes_t bufsize = period * 4;
    snd_pcm_hw_params_set_buffer_size_near(pcm, hw, &bufsize);
    err = snd_pcm_hw_params(pcm, hw);
    if (err < 0) {
        fprintf(stderr, "[audio] snd_pcm_hw_params: %s\n", snd_strerror(err));
        snd_pcm_close(pcm);
        return false;
    }
    snd_pcm_prepare(pcm);
    pcm_ = pcm;
    fprintf(stderr, "[audio] playback: %s @ %d Hz mono\n",
            playback_device_.c_str(), play_rate_);
    return true;
}

void RespeakerAudioIO::ClosePlayback() {
    if (pcm_ != nullptr) {
        snd_pcm_t* pcm = static_cast<snd_pcm_t*>(pcm_);
        snd_pcm_drop(pcm);
        snd_pcm_close(pcm);
        pcm_ = nullptr;
    }
}

bool RespeakerAudioIO::Start() {
    if (rs_ == nullptr || pcm_ == nullptr) return false;
    interrupt_ = false;
    running_.store(true);
    if (!static_cast<respeaker::ReSpeaker*>(rs_)->Start(&interrupt_)) {
        fprintf(stderr, "[audio] librespeaker chain Start failed\n");
        running_.store(false);
        return false;
    }
    started_ = true;
    static_cast<respeaker::ReSpeaker*>(rs_)->Resume();
    capture_thread_ = std::thread([this] { CaptureLoop(); });
    playback_thread_ = std::thread([this] { PlaybackLoop(); });
    return true;
}

void RespeakerAudioIO::Stop() {
    running_.store(false);
    interrupt_ = true;
    if (rs_ != nullptr && started_) {
        static_cast<respeaker::ReSpeaker*>(rs_)->Stop();
        started_ = false;
    }
    if (capture_thread_.joinable()) capture_thread_.join();
    play_cv_.notify_all();
    if (playback_thread_.joinable()) playback_thread_.join();
    ClosePlayback();
    {
        std::lock_guard<std::mutex> lock(play_mutex_);
        play_pending_.clear();
    }
}

void RespeakerAudioIO::CaptureLoop() {
    auto* rs = static_cast<respeaker::ReSpeaker*>(rs_);
    while (running_.load()) {
        std::string blk = rs->Listen(kListenWindowMs);
        if (!running_.load()) break;
        const size_t samples = blk.size() / sizeof(int16_t);
        if (samples == 0 || !capture_cb_) continue;
        capture_cb_(reinterpret_cast<const int16_t*>(blk.data()), samples);
    }
}

bool RespeakerAudioIO::Play(const int16_t* data, size_t samples) {
    if (data == nullptr || samples == 0) return true;
    if (pcm_ == nullptr) return false;
    std::lock_guard<std::mutex> lock(play_mutex_);
    if (play_pending_.size() + samples > kMaxPendingSamples) {
        return false;
    }
    play_pending_.insert(play_pending_.end(), data, data + samples);
    play_cv_.notify_one();
    return true;
}

void RespeakerAudioIO::FlushPlayback() {
    {
        std::lock_guard<std::mutex> lock(play_mutex_);
        play_pending_.clear();
    }
    if (pcm_ != nullptr) {
        snd_pcm_t* pcm = static_cast<snd_pcm_t*>(pcm_);
        snd_pcm_drop(pcm);
        snd_pcm_prepare(pcm);
    }
}

void RespeakerAudioIO::PlaybackLoop() {
    if (pcm_ == nullptr) return;
    snd_pcm_t* pcm = static_cast<snd_pcm_t*>(pcm_);
    std::vector<int16_t> chunk;
    chunk.reserve(2048);
    while (running_.load()) {
        {
            std::unique_lock<std::mutex> lock(play_mutex_);
            play_cv_.wait_for(lock, std::chrono::milliseconds(100), [this] {
                return !play_pending_.empty() || !running_.load();
            });
            if (!running_.load() && play_pending_.empty()) break;
            const size_t take = std::min<size_t>(play_pending_.size(), 1600);
            if (take == 0) continue;
            chunk.assign(play_pending_.begin(), play_pending_.begin() + take);
            play_pending_.erase(play_pending_.begin(), play_pending_.begin() + take);
        }
        const int vol = volume_.load();
        if (vol != 100) {
            for (auto& s : chunk) {
                s = static_cast<int16_t>((static_cast<int32_t>(s) * vol) / 100);
            }
        }
        size_t off = 0;
        while (off < chunk.size() && running_.load()) {
            snd_pcm_sframes_t w = snd_pcm_writei(pcm, chunk.data() + off,
                                                 chunk.size() - off);
            if (w < 0) {
                w = snd_pcm_recover(pcm, static_cast<int>(w), 1);
                if (w < 0) {
                    fprintf(stderr, "[audio] playback recover: %s\n",
                            snd_strerror(static_cast<int>(w)));
                    break;
                }
            }
            off += static_cast<size_t>(w);
        }
    }
}

}  // namespace xzcli

#endif  // XZ_USE_RESPEAKER_BACKEND