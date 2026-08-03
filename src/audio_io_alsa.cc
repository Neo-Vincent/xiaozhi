#include "audio_io_alsa.h"

#include <poll.h>
#include <unistd.h>

#include <cstring>
#include <string>

namespace xzcli {

namespace {
// Opens a PCM device. If the preferred rate isn't supported, tries common
// fallback rates and returns the one that worked via actual_rate. The playback
// device may be opened with `pref_channels` (the R1 AK7755 needs stereo); the
// negotiated channel count is returned via actual_channels.
snd_pcm_t* OpenPcm(const char* name, snd_pcm_stream_t stream, int preferred_rate,
                   int pref_channels, int& actual_rate, int& actual_channels) {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, name, stream, 0);
    if (rc < 0) {
        fprintf(stderr, "[alsa] open %s failed: %s\n", name, snd_strerror(rc));
        return nullptr;
    }

    static const int kFallbacks[] = {48000, 44100, 32000, 24000, 16000, 8000};
    int chosen = preferred_rate;
    int chosen_ch = pref_channels;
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
        if (snd_pcm_hw_params_set_channels(pcm, params, static_cast<unsigned>(chosen_ch)) < 0) {
            // Fall back to mono if the device rejects the preferred channel count.
            chosen_ch = 1;
            if (snd_pcm_hw_params_set_channels(pcm, params, 1) < 0) {
                continue;
            }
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
    actual_channels = chosen_ch;
    return pcm;
}

// Set a single ALSA mixer/control element on the given control handle.
// Handles ENUMERATED (by item name) and INTEGER/BOOLEAN (by number) types.
// Returns true if the control was found and written.
// Set a single ALSA mixer/control element on the given control handle.
//   - ENUMERATED: set by item index (R1 item order is stable, see tinymix).
//   - INTEGER/BOOLEAN: set by number.
// Returns true if the control was found and written.
bool SetControl(snd_ctl_t* ctl, const char* name, int enum_index_or_value,
                bool is_enum) {
    snd_ctl_elem_id_t* id = nullptr;
    snd_ctl_elem_id_alloca(&id);
    snd_ctl_elem_id_set_interface(id, SND_CTL_ELEM_IFACE_MIXER);
    snd_ctl_elem_id_set_name(id, name);

    snd_ctl_elem_info_t* info = nullptr;
    snd_ctl_elem_info_alloca(&info);
    snd_ctl_elem_info_set_id(info, id);
    if (snd_ctl_elem_info(ctl, info) < 0) {
        return false;  // control doesn't exist on this card
    }

    snd_ctl_elem_value_t* val = nullptr;
    snd_ctl_elem_value_alloca(&val);
    snd_ctl_elem_value_set_id(val, id);

    switch (snd_ctl_elem_info_get_type(info)) {
        case SND_CTL_ELEM_TYPE_ENUMERATED: {
            if (!is_enum) return false;
            unsigned int items = snd_ctl_elem_info_get_items(info);
            if (enum_index_or_value < 0 ||
                static_cast<unsigned int>(enum_index_or_value) >= items) {
                return false;
            }
            snd_ctl_elem_value_set_enumerated(
                val, 0, static_cast<unsigned int>(enum_index_or_value));
            break;
        }
        case SND_CTL_ELEM_TYPE_BOOLEAN:
        case SND_CTL_ELEM_TYPE_INTEGER: {
            if (is_enum) return false;
            snd_ctl_elem_value_set_integer(val, 0, enum_index_or_value);
            break;
        }
        default:
            return false;
    }
    return snd_ctl_elem_write(ctl, val) == 0;
}

// Configure the Phicomm R1 AK7755 codec for direct speaker playback. This is
// what r1-setup-audio.sh does; doing it from the backend means the embedded
// APK works even though it cannot run shell scripts. All calls are optional:
// on devices/cards that don't expose these controls they simply no-op.
void ConfigureR1Codec(int card) {
    char ctl_name[16];
    snprintf(ctl_name, sizeof(ctl_name), "hw:%d", card);
    snd_ctl_t* ctl = nullptr;
    if (snd_ctl_open(&ctl, ctl_name, 0) < 0) {
        return;
    }
    // enum controls: value is the item index (order verified via tinymix)
    struct Ctrl { const char* name; int value; bool is_enum; };
    static const Ctrl kCtrls[] = {
        // Clock: enable CLKO output and auto-match the sample rate (256fs).
        // Without these the AK7755 produces no master clock and playback is
        // silent or pitch-shifted/distorted.
        {"CLKO pin", 1, true},            // CLKO Out Enable
        {"CLKO Output Clock", 6, true},   // 256fs
        // Direct DAC input from the serial SDIN1 port (bypasses the DSP which
        // needs its firmware; SDIN1 is the working path on the R1).
        {"DAC MUX", 3, true},             // SDIN1
        // Unmute, full digital volume.
        {"DAC Mute", 0, false},
        {"DAC Digital Volume L", 255, false},
        {"DAC Digital Volume R", 255, false},
        // Analog line-out feeding the TPA3118D2 speaker amp.
        {"Line Out Volume 1", 15, false},
        {"Line Out Volume 2", 15, false},
        {"LineOut Amp1", 1, true},        // On
        {"LineOut Amp2", 1, true},        // On
    };
    int applied = 0;
    std::string missing;
    constexpr int kTotal = static_cast<int>(sizeof(kCtrls) / sizeof(kCtrls[0]));
    for (const Ctrl& c : kCtrls) {
        if (!SetControl(ctl, c.name, c.value, c.is_enum)) {
            missing += std::string(" ") + c.name;
        } else {
            applied++;
        }
    }
    snd_ctl_close(ctl);
    fprintf(stderr, "[alsa] R1 codec config on %s: %d/%d applied%s%s\n", ctl_name,
            applied, kTotal, missing.empty() ? "" : " missing:", missing.c_str());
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
    int play_pref = play_rate ? std::atoi(play_rate)
                              : (playback_pref_rate_ > 0 ? playback_pref_rate_ : sample_rate_);

    int cap_ch = 1;
    capture_ = OpenPcm(capture_name ? capture_name : "default", SND_PCM_STREAM_CAPTURE,
                       cap_pref, 1, capture_hw_rate_, cap_ch);
    // Playback is opened stereo: the R1 AK7755 speaker path (DAC MUX=SDIN1)
    // only reproduces audio when fed 2 channels; mono yields a transient pop.
    int play_ch = 2;
    playback_ = OpenPcm(playback_name ? playback_name : "default", SND_PCM_STREAM_PLAYBACK,
                        play_pref, play_ch, playback_hw_rate_, playback_channels_);
    if (capture_ == nullptr || playback_ == nullptr) {
        return false;
    }

    // Self-configure the R1 AK7755 codec for speaker playback (direct SDIN1 +
    // CLKO). Derives the mixer card from the playback device ("plughw:2,0" ->
    // card 2). Silently no-ops on cards without these controls (desktop Linux).
    const char* play_dev = playback_name ? playback_name : "default";
    codec_card_ = -1;
    if (std::strncmp(play_dev, "plughw:", 7) == 0 ||
        std::strncmp(play_dev, "hw:", 3) == 0) {
        int card = -1;
        if (std::sscanf(play_dev + std::strcspn(play_dev, "0123456789"), "%d", &card) == 1 &&
            card >= 0) {
            codec_card_ = card;
            ConfigureR1Codec(card);
        }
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
    // The R1 AK7755 driver powers the codec down after an idle playback and
    // resets our mixer config (CLKO/L, DAC mute, volume). Re-apply it whenever
    // the stream is idle/prepared so the next burst is audible.
    if (codec_card_ >= 0) {
        snd_pcm_state_t st = snd_pcm_state(playback_);
        if (st == SND_PCM_STATE_PREPARED || st == SND_PCM_STATE_SUSPENDED ||
            st == SND_PCM_STATE_XRUN) {
            if (st == SND_PCM_STATE_XRUN) {
                snd_pcm_prepare(playback_);
            }
            ConfigureR1Codec(codec_card_);
        }
    }
    if (playback_hw_rate_ != sample_rate_) {
        // Resample app-rate PCM to hardware rate, then write.
        playback_resample_buf_.clear();
        playback_resampler_.Process(data, samples, playback_resample_buf_);
        data = playback_resample_buf_.data();
        samples = playback_resample_buf_.size();
    }
    if (playback_channels_ == 2) {
        // The R1 AK7755 needs stereo; expand the mono PCM to interleaved L/R.
        playback_stereo_buf_.resize(samples * 2);
        if (volume_percent_ >= 100) {
            for (size_t i = 0; i < samples; i++) {
                playback_stereo_buf_[2 * i] = data[i];
                playback_stereo_buf_[2 * i + 1] = data[i];
            }
        } else {
            const int32_t vol = volume_percent_;
            for (size_t i = 0; i < samples; i++) {
                int32_t v = (static_cast<int32_t>(data[i]) * vol) / 100;
                if (v > 32767) v = 32767;
                if (v < -32768) v = -32768;
                playback_stereo_buf_[2 * i] = static_cast<int16_t>(v);
                playback_stereo_buf_[2 * i + 1] = static_cast<int16_t>(v);
            }
        }
        data = playback_stereo_buf_.data();
        samples = playback_stereo_buf_.size() / 2;  // frames, not samples
    } else if (volume_percent_ < 100) {
        // Mono device: scale into a temp buffer (never mutate the caller's data).
        playback_volume_buf_.resize(samples);
        const int32_t vol = volume_percent_;
        for (size_t i = 0; i < samples; i++) {
            int32_t v = (static_cast<int32_t>(data[i]) * vol) / 100;
            if (v > 32767) v = 32767;
            if (v < -32768) v = -32768;
            playback_volume_buf_[i] = static_cast<int16_t>(v);
        }
        data = playback_volume_buf_.data();
    }
    snd_pcm_sframes_t n = snd_pcm_writei(playback_, data, static_cast<snd_pcm_uframes_t>(samples));
    if (n < 0) {
        if (n == -EPIPE) {
            snd_pcm_prepare(playback_);
            if (codec_card_ >= 0) {
                ConfigureR1Codec(codec_card_);
            }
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
