#include "audio_io_alsa.h"

#include <poll.h>
#include <unistd.h>

#include <cstring>

namespace xzcli {

namespace {
// Opens a PCM device. If the preferred rate isn't supported, tries common
// fallback rates and returns the one that worked via actual_rate.
snd_pcm_t* OpenPcm(const char* name, snd_pcm_stream_t stream, int preferred_rate,
                   int& actual_rate) {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, name, stream, 0);
    if (rc < 0) {
        fprintf(stderr, "[alsa] open %s failed: %s\n", name, snd_strerror(rc));
        return nullptr;
    }

    static const int kFallbacks[] = {48000, 44100, 32000, 24000, 16000, 8000};
    int chosen = preferred_rate;
    bool opened = false;
    for (int attempt = 0; attempt <= 6 && !opened; attempt++) {
        int rate = (attempt == 0) ? preferred_rate : kFallbacks[attempt - 1];
        snd_pcm_hw_params_t* params = nullptr;
        snd_pcm_hw_params_alloca(&params);
        if (snd_pcm_hw_params_any(pcm, params) < 0) {
            break;
        }
        if (snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0) {
            continue;
        }
        if (snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S16_LE) < 0) {
            continue;
        }
        if (snd_pcm_hw_params_set_channels(pcm, params, 1) < 0) {
            continue;
        }
        unsigned rate_val = static_cast<unsigned>(rate);
        if (snd_pcm_hw_params_set_rate_near(pcm, params, &rate_val, nullptr) < 0) {
            continue;
        }
        if (snd_pcm_hw_params(pcm, params) < 0) {
            continue;
        }
        // Set a small buffer/period for low latency.
        snd_pcm_uframes_t period = 512;
        snd_pcm_uframes_t buffer = 4096;
        snd_pcm_hw_params_set_period_size_near(pcm, params, &period, nullptr);
        snd_pcm_hw_params_set_buffer_size_near(pcm, params, &buffer);
        if (snd_pcm_hw_params(pcm, params) < 0) {
            continue;
        }
        chosen = static_cast<int>(rate_val);
        opened = true;
    }
    if (!opened) {
        fprintf(stderr, "[alsa] cannot configure %s at any supported rate\n", name);
        snd_pcm_close(pcm);
        return nullptr;
    }
    actual_rate = chosen;
    return pcm;
}
}  // namespace

AlsaAudioIO::AlsaAudioIO() = default;

AlsaAudioIO::~AlsaAudioIO() {
    Stop();
}

bool AlsaAudioIO::Init(int sample_rate, size_t frame_samples) {
    sample_rate_ = sample_rate;
    frame_samples_ = frame_samples;
    play_buffer_.reserve(frame_samples * 64);

    // Device names via env vars or SetDevices(). On the Phicomm R1:
    //   capture:  "plughw:1,0" (RK_MA4 4-mic array, 48 kHz) or "AndroidCapture"
    //   playback: "plughw:2,0" (AK7755 speaker)
    const char* capture_env = getenv("XIAOZHI_ALSA_CAPTURE");
    const char* playback_env = getenv("XIAOZHI_ALSA_PLAYBACK");
    const char* capture_name = capture_env ? capture_env : capture_device_.c_str();
    const char* playback_name = playback_env ? playback_env : playback_device_.c_str();
    const char* cap_rate = getenv("XIAOZHI_ALSA_CAPTURE_RATE");
    const char* play_rate = getenv("XIAOZHI_ALSA_PLAYBACK_RATE");

    int cap_pref = cap_rate ? std::atoi(cap_rate) : sample_rate_;
    int play_pref = play_rate ? std::atoi(play_rate) : sample_rate_;

    capture_ = OpenPcm(capture_name ? capture_name : "default", SND_PCM_STREAM_CAPTURE,
                       cap_pref, capture_hw_rate_);
    playback_ = OpenPcm(playback_name ? playback_name : "default", SND_PCM_STREAM_PLAYBACK,
                        play_pref, playback_hw_rate_);
    if (capture_ == nullptr || playback_ == nullptr) {
        return false;
    }

    // If hardware rate differs from app rate, configure resamplers.
    capture_resampler_.Configure(capture_hw_rate_, sample_rate_);
    playback_resampler_.Configure(sample_rate_, playback_hw_rate_);
    fprintf(stderr, "[alsa] capture hw=%dHz app=%dHz, playback hw=%dHz app=%dHz\n",
            capture_hw_rate_, sample_rate_, playback_hw_rate_, sample_rate_);
    return true;
}

void AlsaAudioIO::SetCaptureCallback(CaptureCallback cb) {
    capture_cb_ = std::move(cb);
}

bool AlsaAudioIO::Start() {
    if (capture_cb_ == nullptr) {
        return false;
    }
    running_ = true;
    capture_thread_ = std::thread(&AlsaAudioIO::CaptureLoop, this);
    return true;
}

void AlsaAudioIO::CaptureLoop() {
    // Read in hardware-rate frames. Compute how many hw samples correspond to
    // the app's frame_samples at the app rate.
    const size_t hw_frame =
        static_cast<size_t>(capture_hw_rate_) * frame_samples_ / sample_rate_;
    capture_buf_.resize(hw_frame ? hw_frame : frame_samples_);
    resample_buf_.clear();
    snd_pcm_prepare(capture_);
    while (running_) {
        snd_pcm_sframes_t n =
            snd_pcm_readi(capture_, capture_buf_.data(), static_cast<snd_pcm_uframes_t>(capture_buf_.size()));
        if (n < 0) {
            if (n == -EPIPE) {
                snd_pcm_prepare(capture_);
                continue;
            }
            fprintf(stderr, "[alsa] capture error: %s\n", snd_strerror(static_cast<int>(n)));
            continue;
        }
        // Resample to app rate.
        resample_buf_.clear();
        capture_resampler_.Process(capture_buf_.data(), static_cast<size_t>(n), resample_buf_);
        size_t off = 0;
        while (off + frame_samples_ <= resample_buf_.size()) {
            if (capture_cb_) {
                capture_cb_(resample_buf_.data() + off, frame_samples_);
            }
            off += frame_samples_;
        }
        if (off > 0 && off < resample_buf_.size()) {
            // Keep remainder for next iteration.
            resample_buf_.erase(resample_buf_.begin(), resample_buf_.begin() + off);
        } else if (off >= resample_buf_.size()) {
            resample_buf_.clear();
        }
    }
}

bool AlsaAudioIO::Play(const int16_t* data, size_t samples) {
    std::lock_guard<std::mutex> lock(play_mutex_);
    if (playback_ == nullptr) {
        return false;
    }
    if (playback_hw_rate_ != sample_rate_) {
        // Resample app-rate PCM to hardware rate, then write.
        playback_resample_buf_.clear();
        playback_resampler_.Process(data, samples, playback_resample_buf_);
        data = playback_resample_buf_.data();
        samples = playback_resample_buf_.size();
    }
    snd_pcm_sframes_t n = snd_pcm_writei(playback_, data, static_cast<snd_pcm_uframes_t>(samples));
    if (n < 0) {
        if (n == -EPIPE) {
            snd_pcm_prepare(playback_);
            snd_pcm_writei(playback_, data, static_cast<snd_pcm_uframes_t>(samples));
            return true;
        }
        return false;
    }
    return true;
}

void AlsaAudioIO::FlushPlayback() {
    std::lock_guard<std::mutex> lock(play_mutex_);
    play_buffer_.clear();
    if (playback_ != nullptr) {
        snd_pcm_drop(playback_);
        snd_pcm_prepare(playback_);
    }
}

void AlsaAudioIO::Stop() {
    running_ = false;
    if (capture_thread_.joinable()) {
        capture_thread_.join();
    }
    if (capture_ != nullptr) {
        snd_pcm_close(capture_);
        capture_ = nullptr;
    }
    if (playback_ != nullptr) {
        snd_pcm_close(playback_);
        playback_ = nullptr;
    }
}

}  // namespace xzcli
