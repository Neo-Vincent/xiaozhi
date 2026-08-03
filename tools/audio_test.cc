// Standalone audio-output test tool (ALSA only).
//
// Purpose: isolate the R1 speaker chain (codec mixer -> DAC -> amplifier ->
// speaker) from the xiaozhi protocol / TTS / music stack. If a tone or WAV
// plays here but the assistant is silent, the problem is upstream (decode,
// resample, protocol). If even the tone is silent, the problem is the ALSA
// device config / mixer (run r1-setup-audio.sh) or the hardware itself.
//
// Modes:
//   xz_audio_test list [-d <device>]              enumerate ALSA sound cards
//   xz_audio_test probe [-d <device>]             dump supported formats/rates/channels
//   xz_audio_test tone  [-d <device>] [-r <hz>] [-f <freq>] [-s <secs>] [-v <0-100>] [--sweep] [--loop]
//   xz_audio_test wav   <file.wav> [-d <device>] [--loop]
//   xz_audio_test raw   <file.raw> -r <hz> [-d <device>]   (S16_LE mono PCM)
//   xz_audio_test rec   <out.raw> -i <capture-dev> -r <hz> -s <secs>   (record S16_LE mono)
//   xz_audio_test gpio  <gpio> <0|1|r>             set/read a GPIO via /dev/mem (root)
//
// Common options:
//   -d, --device <name>   ALSA playback device (default: $XIAOZHI_ALSA_PLAYBACK
//                         else "default"). On the R1: plughw:2,0 (AK7755).
//   -c, --channels <1|2>  force output channels (default 1)
//   -r, --rate <hz>       sample rate for tone/raw (default 48000)
//   -v, --volume <0-100>  amplitude % for tone (default 50)
//
// "rec" capture device: default $XIAOZHI_ALSA_CAPTURE or "default".
// On the R1: plughw:1,0 (RK_MA4 4-mic array, 48 kHz).
//
// On the R1, run r1-setup-audio.sh first to unmute the DAC:
//   adb shell "cd /data/local/tmp/xz && sh r1-setup-audio.sh; LD_LIBRARY_PATH=. ./xz_audio_test tone -d plughw:2,0 -r 48000 -f 440 -s 5"
#include <alsa/asoundlib.h>
#include <sys/stat.h>
#include <sys/mman.h>
#include <fcntl.h>

#include <chrono>
#include <thread>

#include "resampler.h"

using xzcli::Resampler;

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

struct Options {
    std::string mode;
    std::string device;
    std::string input;
    std::string file;
    int rate = 48000;
    int channels = 1;
    int freq = 440;
    int seconds = 3;
    int volume = 50;
    bool sweep = false;
    bool loop = false;
};
void Usage(const char* prog) {
    fprintf(stderr,
        "Usage:\n"
        "  %s list [-d <device>]\n"
        "  %s probe [-d <device>]\n"
        "  %s tone [-d <device>] [-r <hz>] [-f <freq>] [-s <secs>] [-v <0-100>] [-c <1|2>] [--sweep] [--loop]\n"
        "  %s wav <file.wav> [-d <device>] [-c <1|2>] [--loop]\n"
        "  %s raw <file.raw> -r <hz> [-d <device>] [-c <1|2>]\n"
        "  %s rec <out.raw> -i <capture-dev> -r <hz> -s <secs>\n"
        "\n"
        "  -d, --device <name>   ALSA playback device (default $XIAOZHI_ALSA_PLAYBACK or 'default')\n"
        "                        R1: -d plughw:2,0  (AK7755 speaker)\n"
        "  -i, --input <name>    ALSA capture device for rec (default $XIAOZHI_ALSA_CAPTURE or 'default')\n"
        "                        R1: -i plughw:1,0  (RK_MA4 mic array)\n"
        "  -c, --channels <1|2>  force output channels (default 1)\n"
        "  -r, --rate <hz>       sample rate for tone/raw/rec (default 48000)\n"
        "  -f, --freq <hz>       sine frequency (default 440)\n"
        "  -s, --seconds <secs>  tone duration / record length (default 3)\n"
        "  -v, --volume <0-100>  tone amplitude %% (default 50)\n"
        "      --sweep           frequency sweep 100Hz->8kHz instead of fixed tone\n"
        "      --loop            repeat forever (Ctrl-C to stop)\n"
        "  -h, --help\n",
        prog, prog, prog, prog, prog, prog);
}

std::string DefaultDevice() {
    const char* env = getenv("XIAOZHI_ALSA_PLAYBACK");
    if (env != nullptr && *env != '\0') {
        return env;
    }
    return "default";
}

std::string DefaultCapture() {
    const char* env = getenv("XIAOZHI_ALSA_CAPTURE");
    if (env != nullptr && *env != '\0') {
        return env;
    }
    return "default";
}

int ListDevices(const std::string& device) {
    // Card enumeration, printing both friendly names and plughw:C,D handles.
    int card = -1;
    int err = snd_card_next(&card);
    if (err < 0) {
        fprintf(stderr, "snd_card_next: %s\n", snd_strerror(err));
        return 1;
    }
    if (card == -1) {
        fprintf(stderr, "no sound cards found. Is /dev/snd world-accessible?\n");
        return 1;
    }
    while (card >= 0) {
        char card_name[64] = {0};
        snprintf(card_name, sizeof(card_name), "hw:%d", card);
        snd_ctl_t* ctl = nullptr;
        if (snd_ctl_open(&ctl, card_name, 0) == 0) {
            snd_ctl_card_info_t* info = nullptr;
            snd_ctl_card_info_alloca(&info);
            if (snd_ctl_card_info(ctl, info) == 0) {
                fprintf(stderr, "card %d: %s (%s)\n", card,
                        snd_ctl_card_info_get_name(info),
                        snd_ctl_card_info_get_id(info));
            }
            // PCM devices
            int dev = -1;
            while (snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
                snd_pcm_info_t* pcm_info = nullptr;
                snd_pcm_info_alloca(&pcm_info);
                snd_pcm_info_set_device(pcm_info, static_cast<unsigned>(dev));
                snd_pcm_info_set_subdevice(pcm_info, 0);
                snd_pcm_info_set_stream(pcm_info, SND_PCM_STREAM_PLAYBACK);
                char name[128];
                snprintf(name, sizeof(name), "plughw:%d,%d", card, dev);
                if (snd_ctl_pcm_info(ctl, pcm_info) == 0) {
                    fprintf(stderr, "  playback: %s  \"%s\"\n", name,
                            snd_pcm_info_get_name(pcm_info));
                } else {
                    // No playback subdevice; report name anyway so the user can
                    // spot the right card for capture (plughw:1,0 mic array).
                    fprintf(stderr, "  (no playback on %s; likely capture-only)\n", name);
                }
            }
            snd_ctl_close(ctl);
        }
        if (snd_card_next(&card) < 0) break;
    }
    // Default name hint list too.
    void** hints = nullptr;
    if (snd_device_name_hint(-1, "pcm", &hints) == 0) {
        fprintf(stderr, "PCM device hints:\n");
        for (void** h = hints; *h != nullptr; h++) {
            const char* nm = snd_device_name_get_hint(*h, "NAME");
            const char* desc = snd_device_name_get_hint(*h, "DESC");
            const char* ioid = snd_device_name_get_hint(*h, "IOID");
            if (nm != nullptr) {
                fprintf(stderr, "  %s  [%s] %s\n", nm, ioid ? ioid : "any",
                        desc ? desc : "");
            }
            if (nm) free((void*)nm);
            if (desc) free((void*)desc);
            if (ioid) free((void*)ioid);
        }
        snd_device_name_free_hint(hints);
    }
    (void)device;
    return 0;
}

int ProbeDevice(const std::string& device) {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, device.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0) {
        fprintf(stderr, "[audio_test] open %s failed: %s\n", device.c_str(),
                snd_strerror(rc));
        return 1;
    }
    fprintf(stderr, "[audio_test] %s:\n", device.c_str());
    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    if (snd_pcm_hw_params_any(pcm, params) == 0) {
        unsigned int rmin = 0, rmax = 0;
        snd_pcm_hw_params_get_rate_min(params, &rmin, nullptr);
        snd_pcm_hw_params_get_rate_max(params, &rmax, nullptr);
        fprintf(stderr, "  rate: %u - %u Hz\n", rmin, rmax);
        unsigned int cmin = 0, cmax = 0;
        snd_pcm_hw_params_get_channels_min(params, &cmin);
        snd_pcm_hw_params_get_channels_max(params, &cmax);
        fprintf(stderr, "  channels: %u - %u\n", cmin, cmax);
        unsigned int pmax = 0;
        snd_pcm_hw_params_get_periods_max(params, &pmax, nullptr);
        (void)pmax;
        snd_pcm_format_mask_t* mask = nullptr;
        snd_pcm_format_mask_alloca(&mask);
        snd_pcm_hw_params_get_format_mask(params, mask);
        for (int f = 0; f <= SND_PCM_FORMAT_LAST; f++) {
            if (snd_pcm_format_mask_test(mask, static_cast<snd_pcm_format_t>(f))) {
                fprintf(stderr, "  format: %s\n", snd_pcm_format_name(static_cast<snd_pcm_format_t>(f)));
            }
        }
    }
    snd_pcm_close(pcm);

    // Capture probe (informational).
    snd_pcm_t* cp = nullptr;
    rc = snd_pcm_open(&cp, device.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (rc == 0) {
        fprintf(stderr, "[audio_test] %s also supports CAPTURE\n", device.c_str());
        snd_pcm_close(cp);
    }
    return 0;
}

// Open a playback device at the preferred rate/channels, falling back through
// common rates like the main app does. Reports the actual rate/channels.
bool OpenPlayback(const std::string& name, int pref_rate, int pref_channels,
                  int& actual_rate, int& actual_channels, snd_pcm_t** pcm_out) {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, name.c_str(), SND_PCM_STREAM_PLAYBACK, 0);
    if (rc < 0) {
        fprintf(stderr, "[audio_test] open %s failed: %s\n", name.c_str(),
                snd_strerror(rc));
        return false;
    }
    static const int kFallbacks[] = {48000, 44100, 32000, 24000, 16000, 8000};
    bool ok = false;
    for (int attempt = 0; attempt <= 6 && !ok; attempt++) {
        int rate = (attempt == 0) ? pref_rate : kFallbacks[attempt - 1];
        snd_pcm_hw_params_t* params = nullptr;
        snd_pcm_hw_params_alloca(&params);
        if (snd_pcm_hw_params_any(pcm, params) < 0) continue;
        if (snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0)
            continue;
        if (snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S16_LE) < 0)
            continue;
        if (snd_pcm_hw_params_set_channels(pcm, params,
                                           static_cast<unsigned>(pref_channels)) < 0)
            continue;
        unsigned rate_val = static_cast<unsigned>(rate);
        if (snd_pcm_hw_params_set_rate_near(pcm, params, &rate_val, nullptr) < 0)
            continue;
        if (snd_pcm_hw_params(pcm, params) < 0) continue;
        // Try a small exact buffer first (like stock tinyplay: period 1024 x 8
        // periods = 8192). The AK7755 driver ignores *_near and forces a huge
        // 524288-frame buffer whose default start threshold a short clip never
        // reaches. Fall back to _near (still works for tones via pacing).
        snd_pcm_uframes_t period = 1024;
        snd_pcm_uframes_t buffer = 8192;
        if (snd_pcm_hw_params_set_period_size_near(pcm, params, &period, nullptr) == 0 &&
            snd_pcm_hw_params_set_buffer_size_near(pcm, params, &buffer) == 0 &&
            snd_pcm_hw_params(pcm, params) == 0) {
            // ok
        } else {
            if (snd_pcm_hw_params_any(pcm, params) < 0) continue;
            if (snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0)
                continue;
            if (snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S16_LE) < 0)
                continue;
            if (snd_pcm_hw_params_set_channels(pcm, params,
                                               static_cast<unsigned>(pref_channels)) < 0)
                continue;
            unsigned rate_val2 = static_cast<unsigned>(rate);
            if (snd_pcm_hw_params_set_rate_near(pcm, params, &rate_val2, nullptr) < 0)
                continue;
            if (snd_pcm_hw_params(pcm, params) < 0) continue;
        }
        // Start playback immediately (huge default buffer start threshold never
        // reached by a short clip).
        snd_pcm_sw_params_t* sw = nullptr;
        snd_pcm_sw_params_alloca(&sw);
        if (snd_pcm_sw_params_current(pcm, sw) == 0) {
            snd_pcm_sw_params_set_start_threshold(pcm, sw, 1);
            snd_pcm_sw_params_set_avail_min(pcm, sw, 1024);
            snd_pcm_sw_params(pcm, sw);
        }
        actual_rate = static_cast<int>(rate_val);
        actual_channels = pref_channels;
        ok = true;
    }
    if (!ok) {
        fprintf(stderr, "[audio_test] cannot configure %s at any common rate\n",
                name.c_str());
        snd_pcm_close(pcm);
        return false;
    }
    *pcm_out = pcm;
    return true;
}

int PcmWrite(snd_pcm_t* pcm, const int16_t* data, size_t frames) {
    snd_pcm_sframes_t n = snd_pcm_writei(pcm, data, static_cast<snd_pcm_uframes_t>(frames));
    if (n < 0) {
        if (n == -EPIPE) {
            snd_pcm_prepare(pcm);
            n = snd_pcm_writei(pcm, data, static_cast<snd_pcm_uframes_t>(frames));
        }
        if (n < 0) {
            fprintf(stderr, "[audio_test] write error: %s\n", snd_strerror(static_cast<int>(n)));
            return -1;
        }
    }
    if (n < static_cast<snd_pcm_sframes_t>(frames)) {
        fprintf(stderr, "[audio_test] short write: %ld/%zu frames\n", static_cast<long>(n),
                frames);
    }
    return static_cast<int>(n);
}

// Simple linear-interpolation resampler (mono). Good enough for a tone/WAV.
void ResampleMono(const std::vector<int16_t>& in, size_t in_rate, size_t out_rate,
                  std::vector<int16_t>& out) {
    out.clear();
    if (in.empty()) return;
    if (in_rate == out_rate) {
        out = in;
        return;
    }
    double ratio = static_cast<double>(out_rate) / static_cast<double>(in_rate);
    size_t n_out = static_cast<size_t>(static_cast<double>(in.size()) * ratio);
    out.resize(n_out);
    for (size_t i = 0; i < n_out; i++) {
        double pos = static_cast<double>(i) / ratio;
        size_t idx = static_cast<size_t>(pos);
        if (idx >= in.size() - 1) {
            out[i] = in.back();
            continue;
        }
        double frac = pos - idx;
        out[i] = static_cast<int16_t>(in[idx] * (1.0 - frac) + in[idx + 1] * frac);
    }
}

// Write mono PCM (in_rate) to the device, resampling to actual_rate with a
// streaming windowed-sinc resampler and expanding to actual_channels.
// Returns total frames written, or -1.
int WriteMono(snd_pcm_t* pcm, Resampler& rs, const std::vector<int16_t>& mono,
              int in_rate, int out_rate, int out_chan) {
    std::vector<int16_t> rsm;
    if (in_rate != out_rate) {
        rs.Process(mono.data(), mono.size(), rsm);
    } else {
        rsm = mono;
    }
    if (out_chan == 1) {
        return PcmWrite(pcm, rsm.data(), rsm.size());
    }
    std::vector<int16_t> st(rsm.size() * 2);
    for (size_t i = 0; i < rsm.size(); i++) {
        st[2 * i] = rsm[i];
        st[2 * i + 1] = rsm[i];
    }
    return PcmWrite(pcm, st.data(), rsm.size());
}

int RunTone(snd_pcm_t* pcm, const Options& opt, int out_rate, int out_chan) {
    int amp = static_cast<int>(32767 * opt.volume / 100);
    int fade = std::min(static_cast<int>(out_rate / 100), 480);  // ~10ms fade

    int64_t total = static_cast<int64_t>(opt.seconds) * out_rate;
    if (opt.loop) {
        fprintf(stderr, "[audio_test] looping tone %s %d Hz @ %d Hz... Ctrl-C to stop\n",
                opt.sweep ? "sweep" : "", opt.freq, out_rate);
        total = INT64_MAX;
    } else {
        fprintf(stderr, "[audio_test] playing %s %d Hz @ %d Hz, %.1f s (vol %d%%)\n",
                opt.sweep ? "sweep 100Hz->8kHz" : "tone", opt.freq, out_rate,
                static_cast<float>(opt.seconds), opt.volume);
    }

    const size_t kChunk = out_rate / 10;  // 100 ms chunks
    std::vector<int16_t> mono(kChunk);
    Resampler rs;
    rs.Configure(out_rate, out_rate);
    int64_t played = 0;
    int t = 0;
    while (opt.loop || played < total) {
        for (size_t i = 0; i < kChunk; i++) {
            double f = static_cast<double>(opt.freq);
            if (opt.sweep) {
                // Log sweep 100 Hz -> 8 kHz over `seconds`.
                double sec = static_cast<double>(t) / out_rate;
                double dur = std::max(static_cast<double>(opt.seconds), 1.0);
                double prog = std::fmin(1.0, sec / dur);
                f = 100.0 * std::pow(80.0, prog);
            }
            double v = std::sin(2.0 * M_PI * f * static_cast<double>(t) / out_rate) * amp;
            // Fade in/out at the very start/end of a single (non-loop) tone.
            if (!opt.loop && played + static_cast<int64_t>(i) < static_cast<int64_t>(fade)) {
                v *= static_cast<double>(played + static_cast<int64_t>(i)) / fade;
            }
            if (!opt.loop &&
                played + static_cast<int64_t>(i) >= total - static_cast<int64_t>(fade)) {
                v *= static_cast<double>(total - (played + static_cast<int64_t>(i))) / fade;
            }
            mono[i] = static_cast<int16_t>(v);
            t++;
        }
        int n = WriteMono(pcm, rs, mono, out_rate, out_rate, out_chan);
        if (n < 0) return 1;
        played += n;
    }
    return 0;
}

struct WavInfo {
    int rate = 0;
    int channels = 0;
    int bits = 0;
    std::vector<int16_t> samples;  // interleaved
};

bool LoadWav(const std::string& path, WavInfo& w) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        fprintf(stderr, "[audio_test] cannot open %s\n", path.c_str());
        return false;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 44) {
        fclose(f);
        fprintf(stderr, "[audio_test] %s too small to be WAV\n", path.c_str());
        return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    if (fread(buf.data(), 1, buf.size(), f) != buf.size()) {
        fclose(f);
        return false;
    }
    fclose(f);

    if (memcmp(buf.data(), "RIFF", 4) != 0 || memcmp(buf.data() + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "[audio_test] %s is not a RIFF/WAVE file\n", path.c_str());
        return false;
    }
    size_t off = 12;
    bool have_fmt = false;
    bool have_data = false;
    while (off + 8 <= buf.size()) {
        const char* id = reinterpret_cast<const char*>(buf.data() + off);
        uint32_t chunk_size;
        memcpy(&chunk_size, buf.data() + off + 4, 4);
        if (memcmp(id, "fmt ", 4) == 0) {
            uint16_t tag, channels, bits;
            uint32_t rate;
            memcpy(&tag, buf.data() + off + 8, 2);
            memcpy(&channels, buf.data() + off + 10, 2);
            memcpy(&rate, buf.data() + off + 12, 4);
            memcpy(&bits, buf.data() + off + 22, 2);
            if (tag != 1) {  // PCM only
                fprintf(stderr, "[audio_test] only PCM WAV supported (format tag %u)\n", tag);
                return false;
            }
            w.rate = static_cast<int>(rate);
            w.channels = static_cast<int>(channels);
            w.bits = static_cast<int>(bits);
            have_fmt = true;
        } else if (memcmp(id, "data", 4) == 0) {
            size_t n = chunk_size;
            if (off + 8 + n > buf.size()) n = buf.size() - off - 8;
            w.samples.resize(n / 2);
            memcpy(w.samples.data(), buf.data() + off + 8, n);
            have_data = true;
            break;
        }
        off += 8 + chunk_size + (chunk_size & 1);
    }
    if (!have_fmt || !have_data || w.rate <= 0 || w.channels <= 0) {
        fprintf(stderr, "[audio_test] malformed WAV (fmt=%d data=%d)\n", have_fmt, have_data);
        return false;
    }
    if (w.bits != 16) {
        fprintf(stderr, "[audio_test] only 16-bit WAV supported (got %d-bit)\n", w.bits);
        return false;
    }
    return true;
}

int RunWav(snd_pcm_t* pcm, const Options& opt, int out_rate, int out_chan) {
    WavInfo w;
    if (!LoadWav(opt.file, w)) return 1;

    // Downmix to mono for playback, like the app's mono pipeline.
    std::vector<int16_t> mono;
    mono.reserve(w.samples.size() / static_cast<size_t>(w.channels));
    for (size_t i = 0; i + static_cast<size_t>(w.channels) <= w.samples.size();
         i += static_cast<size_t>(w.channels)) {
        int32_t acc = 0;
        for (int c = 0; c < w.channels; c++) acc += w.samples[i + static_cast<size_t>(c)];
        mono.push_back(static_cast<int16_t>(acc / w.channels));
    }
    fprintf(stderr,
            "[audio_test] playing %s (%d Hz, %d ch -> mono, resample to %d Hz): %.1f s\n",
            opt.file.c_str(), w.rate, w.channels, out_rate,
            static_cast<float>(mono.size()) / w.rate);

    size_t kChunk = 4800;
    size_t in_pos = 0;
    Resampler rs;
    rs.Configure(w.rate, out_rate);
    // The AK7755 driver forces a huge hw buffer, so snd_pcm_writei does not
    // block. Pace writes to real-time ourselves so playback is not dropped on
    // close.
    auto play_start = std::chrono::steady_clock::now();
    uint64_t frames_written = 0;
    while (true) {
        if (in_pos >= mono.size()) {
            if (!opt.loop) break;
            in_pos = 0;  // replay from start
        }
        size_t n = std::min(kChunk, mono.size() - in_pos);
        if (n == 0) break;
        std::vector<int16_t> chunk(mono.begin() + static_cast<long>(in_pos),
                                   mono.begin() + static_cast<long>(in_pos + n));
        int written = WriteMono(pcm, rs, chunk, w.rate, out_rate, out_chan);
        if (written < 0) return 1;
        in_pos += n;
        frames_written += static_cast<uint64_t>(written);
        // Sleep so total elapsed == played time (real-time pacing).
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - play_start);
        auto expect = std::chrono::milliseconds(
            static_cast<int64_t>(frames_written * 1000LL / out_rate));
        if (expect > elapsed) {
            std::this_thread::sleep_for(expect - elapsed);
        }
    }
    fprintf(stderr, "[audio_test] wrote %llu frames\n",
            static_cast<unsigned long long>(frames_written));
    return 0;
}

int RunRaw(snd_pcm_t* pcm, const Options& opt, int out_rate, int out_chan) {
    FILE* f = fopen(opt.file.c_str(), "rb");
    if (f == nullptr) {
        fprintf(stderr, "[audio_test] cannot open %s\n", opt.file.c_str());
        return 1;
    }
    std::vector<int16_t> mono;
    int16_t s;
    while (fread(&s, sizeof(s), 1, f) == 1) mono.push_back(s);
    fclose(f);
    fprintf(stderr, "[audio_test] playing raw PCM %s (%zu samples @ %d Hz)\n",
            opt.file.c_str(), mono.size(), opt.rate);
    size_t kChunk = 4800;
    size_t in_pos = 0;
    Resampler rs;
    rs.Configure(opt.rate, out_rate);
    auto play_start = std::chrono::steady_clock::now();
    uint64_t frames_written = 0;
    while (in_pos < mono.size()) {
        size_t n = std::min(kChunk, mono.size() - in_pos);
        std::vector<int16_t> chunk(mono.begin() + static_cast<long>(in_pos),
                                   mono.begin() + static_cast<long>(in_pos + n));
        int written = WriteMono(pcm, rs, chunk, opt.rate, out_rate, out_chan);
        if (written < 0) return 1;
        in_pos += n;
        frames_written += static_cast<uint64_t>(written);
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - play_start);
        auto expect = std::chrono::milliseconds(
            static_cast<int64_t>(frames_written * 1000LL / out_rate));
        if (expect > elapsed) {
            std::this_thread::sleep_for(expect - elapsed);
        }
    }
    return 0;
}

int RunRec(const Options& opt) {
    std::string dev = opt.input.empty() ? DefaultCapture() : opt.input;
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, dev.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (rc < 0) {
        fprintf(stderr, "[audio_test] open capture %s failed: %s\n", dev.c_str(),
                snd_strerror(rc));
        return 1;
    }
    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    if (snd_pcm_hw_params_any(pcm, params) < 0 ||
        snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0 ||
        snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S16_LE) < 0 ||
        snd_pcm_hw_params_set_channels(pcm, params, 1) < 0) {
        fprintf(stderr, "[audio_test] capture config failed\n");
        snd_pcm_close(pcm);
        return 1;
    }
    unsigned rate_val = static_cast<unsigned>(opt.rate);
    if (snd_pcm_hw_params_set_rate_near(pcm, params, &rate_val, nullptr) < 0 ||
        snd_pcm_hw_params(pcm, params) < 0) {
        fprintf(stderr, "[audio_test] capture rate %d failed\n", opt.rate);
        snd_pcm_close(pcm);
        return 1;
    }
    int actual_rate = static_cast<int>(rate_val);
    FILE* out = fopen(opt.file.c_str(), "wb");
    if (out == nullptr) {
        fprintf(stderr, "[audio_test] cannot open %s for writing\n", opt.file.c_str());
        snd_pcm_close(pcm);
        return 1;
    }
    fprintf(stderr, "[audio_test] recording %s from %s @ %d Hz for %d s ...\n",
            opt.file.c_str(), dev.c_str(), actual_rate, opt.seconds);
    snd_pcm_prepare(pcm);
    const size_t kChunk = actual_rate / 10;
    std::vector<int16_t> buf(kChunk);
    int64_t want = static_cast<int64_t>(opt.seconds) * actual_rate;
    int64_t got = 0;
    while (got < want) {
        snd_pcm_sframes_t n = snd_pcm_readi(pcm, buf.data(), kChunk);
        if (n < 0) {
            if (n == -EPIPE) {
                snd_pcm_prepare(pcm);
                continue;
            }
            fprintf(stderr, "[audio_test] capture error: %s\n",
                    snd_strerror(static_cast<int>(n)));
            break;
        }
        fwrite(buf.data(), sizeof(int16_t), static_cast<size_t>(n), out);
        got += n;
    }
    fclose(out);
    snd_pcm_close(pcm);
    fprintf(stderr, "[audio_test] recorded %lld samples (%lld ms) -> %s\n",
            static_cast<long long>(got), static_cast<long long>(got * 1000 / actual_rate),
            opt.file.c_str());
    return 0;
}

// Set/read a SoC GPIO via /dev/mem (requires root). RK3229 GPIO banks:
//   gpio0 @ 0x11110000, gpio1 @ 0x11120000, gpio2 @ 0x11130000, gpio3 @ 0x11140000
// Registers: SWPORT_DR (0x00, data), SWPORT_DDR (0x04, direction).
// Used to poke the TPA3118D2 speaker-amp pins (gpio-111 / gpio-113) that the
// codec driver toggles, to test mute/shutdown polarity.
int GpioOp(int gpio, const char* op) {
    const int kBankBases[] = {0x11110000, 0x11120000, 0x11130000, 0x11140000};
    int bank = gpio / 32;
    int bit = gpio % 32;
    if (bank < 0 || bank > 3) {
        fprintf(stderr, "[audio_test] gpio %d out of range\n", gpio);
        return 1;
    }
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        fprintf(stderr, "[audio_test] cannot open /dev/mem (need root)\n");
        return 1;
    }
    void* map = mmap(nullptr, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                     static_cast<off_t>(kBankBases[bank]));
    if (map == MAP_FAILED) {
        fprintf(stderr, "[audio_test] mmap gpio%d failed\n", bank);
        close(fd);
        return 1;
    }
    volatile uint32_t* dr = static_cast<volatile uint32_t*>(map);       // +0x00
    volatile uint32_t* ddr = static_cast<volatile uint32_t*>(map) + 1;  // +0x04

    if (op[0] == 'r') {
        uint32_t v = *dr & (1u << bit) ? 1 : 0;
        uint32_t d = *ddr & (1u << bit) ? 1 : 0;
        fprintf(stderr, "[audio_test] gpio %d: %s (dir %s)\n", gpio, v ? "high" : "low",
                d ? "out" : "in");
    } else {
        int val = op[0] == '1' ? 1 : 0;
        *ddr |= (1u << bit);  // ensure output
        if (val) {
            *dr |= (1u << bit);
        } else {
            *dr &= ~(1u << bit);
        }
        fprintf(stderr, "[audio_test] gpio %d -> %d\n", gpio, val);
    }
    munmap(map, 0x1000);
    close(fd);
    return 0;
}

// Read SoC registers via /dev/mem (root). Used to inspect the RK3229 I2S2
// controller (0x100e0000) TX config during playback.
int RegDump(uint32_t base) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        fprintf(stderr, "[audio_test] cannot open /dev/mem (need root)\n");
        return 1;
    }
    void* map = mmap(nullptr, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                     static_cast<off_t>(base & ~0xFFFu));
    if (map == MAP_FAILED) {
        fprintf(stderr, "[audio_test] mmap 0x%08x failed\n", base);
        close(fd);
        return 1;
    }
    const volatile uint32_t* regs =
        static_cast<const volatile uint32_t*>(map) + ((base & 0xFFF) / 4);
    for (int i = 0; i < 16; i++) {
        fprintf(stderr, "[audio_test] 0x%08x + 0x%02x = 0x%08x\n", base, i * 4, regs[i]);
    }
    munmap(map, 0x1000);
    close(fd);
    return 0;
}

// Write a value to an SoC register via /dev/mem (root).
int RegWrite(uint32_t addr, uint32_t value) {
    int fd = open("/dev/mem", O_RDWR | O_SYNC);
    if (fd < 0) {
        fprintf(stderr, "[audio_test] cannot open /dev/mem (need root)\n");
        return 1;
    }
    void* map = mmap(nullptr, 0x1000, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                     static_cast<off_t>(addr & ~0xFFFu));
    if (map == MAP_FAILED) {
        fprintf(stderr, "[audio_test] mmap 0x%08x failed\n", addr);
        close(fd);
        return 1;
    }
    volatile uint32_t* reg =
        static_cast<volatile uint32_t*>(map) + ((addr & 0xFFF) / 4);
    *reg = value;
    fprintf(stderr, "[audio_test] wrote 0x%08x to 0x%08x (now 0x%08x)\n", value, addr,
            static_cast<unsigned>(*reg));
    munmap(map, 0x1000);
    close(fd);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    Options opt;
    if (argc < 2) {
        Usage(argv[0]);
        return 1;
    }
    opt.mode = argv[1];

    // gpio mode: positional args only, handle before the option parser.
    if (opt.mode == "gpio") {
        if (argc < 4) {
            fprintf(stderr, "usage: %s gpio <num> <0|1|r>\n", argv[0]);
            return 1;
        }
        return GpioOp(std::atoi(argv[2]), argv[3]);
    }

    // reg mode: dump registers at a base address (root).
    if (opt.mode == "reg") {
        if (argc < 3) {
            fprintf(stderr, "usage: %s reg <base-hex>\n", argv[0]);
            return 1;
        }
        return RegDump(static_cast<uint32_t>(strtoul(argv[2], nullptr, 16)));
    }

    // regw mode: write value to an address (root).
    if (opt.mode == "regw") {
        if (argc < 4) {
            fprintf(stderr, "usage: %s regw <addr-hex> <value-hex>\n", argv[0]);
            return 1;
        }
        return RegWrite(static_cast<uint32_t>(strtoul(argv[2], nullptr, 16)),
                        static_cast<uint32_t>(strtoul(argv[3], nullptr, 16)));
    }

    for (int i = 2; i < argc; i++) {
        std::string a = argv[i];
        auto next = [&](const char* n) -> const char* {
            if (i + 1 < argc) return argv[++i];
            fprintf(stderr, "missing value for %s\n", n);
            return nullptr;
        };
        if (a == "-h" || a == "--help") {
            Usage(argv[0]);
            return 0;
        } else         if (a == "-d" || a == "--device") {
            const char* v = next("device");
            if (!v) return 1;
            opt.device = v;
        } else if (a == "-i" || a == "--input") {
            const char* v = next("input");
            if (!v) return 1;
            opt.input = v;
        } else if (a == "-r" || a == "--rate") {
            const char* v = next("rate");
            if (!v) return 1;
            opt.rate = std::atoi(v);
        } else if (a == "-f" || a == "--freq") {
            const char* v = next("freq");
            if (!v) return 1;
            opt.freq = std::atoi(v);
        } else if (a == "-s" || a == "--seconds") {
            const char* v = next("seconds");
            if (!v) return 1;
            opt.seconds = std::atoi(v);
        } else if (a == "-v" || a == "--volume") {
            const char* v = next("volume");
            if (!v) return 1;
            opt.volume = std::atoi(v);
        } else if (a == "-c" || a == "--channels") {
            const char* v = next("channels");
            if (!v) return 1;
            opt.channels = std::atoi(v);
        } else if (a == "--sweep") {
            opt.sweep = true;
        } else if (a == "--loop") {
            opt.loop = true;
        } else if (opt.mode == "wav" || opt.mode == "raw" || opt.mode == "rec") {
            opt.file = a;
        } else {
            fprintf(stderr, "unknown option: %s\n", a.c_str());
            return 1;
        }
    }

    if (opt.mode == "list") {
        return ListDevices(opt.device);
    }
    if (opt.mode == "probe") {
        return ProbeDevice(opt.device.empty() ? DefaultDevice() : opt.device);
    }

    if (opt.mode == "rec") {
        if (opt.file.empty()) {
            fprintf(stderr, "rec mode needs an output file\n");
            return 1;
        }
        return RunRec(opt);
    }

    if (opt.mode == "wav" && opt.file.empty()) {
        fprintf(stderr, "wav mode needs a file\n");
        return 1;
    }
    if (opt.mode == "raw" && opt.file.empty()) {
        fprintf(stderr, "raw mode needs a file and -r <hz>\n");
        return 1;
    }
    if (opt.mode != "tone" && opt.mode != "wav" && opt.mode != "raw") {
        fprintf(stderr, "unknown mode: %s\n", opt.mode.c_str());
        return 1;
    }

    std::string dev = opt.device.empty() ? DefaultDevice() : opt.device;
    int actual_rate = 0, actual_chan = 0;
    snd_pcm_t* pcm = nullptr;
    if (!OpenPlayback(dev, opt.rate, opt.channels, actual_rate, actual_chan, &pcm)) {
        fprintf(stderr,
                "[audio_test] FAILED to open playback device. On the R1 make sure:\n"
                "  - r1-setup-audio.sh was run (DAC Mute=0)\n"
                "  - the device name is right (use 'xz_audio_test list', R1: plughw:2,0)\n");
        return 1;
    }
    fprintf(stderr, "[audio_test] opened %s @ %d Hz, %d ch (preferred %d Hz)\n",
            dev.c_str(), actual_rate, actual_chan, opt.rate);
    snd_pcm_hw_params_t* dbg = nullptr;
    snd_pcm_hw_params_alloca(&dbg);
    if (snd_pcm_hw_params_current(pcm, dbg) == 0) {
        snd_pcm_uframes_t buf = 0, per = 0;
        snd_pcm_hw_params_get_buffer_size(dbg, &buf);
        snd_pcm_hw_params_get_period_size(dbg, &per, nullptr);
        fprintf(stderr, "[audio_test] buffer=%lu period=%lu\n",
                static_cast<unsigned long>(buf), static_cast<unsigned long>(per));
    }
    fprintf(stderr, "[audio_test] device state: %s\n",
            snd_pcm_state_name(snd_pcm_state(pcm)));

    int rc = 0;
    if (opt.mode == "tone") {
        rc = RunTone(pcm, opt, actual_rate, actual_chan);
    } else if (opt.mode == "wav") {
        rc = RunWav(pcm, opt, actual_rate, actual_chan);
    } else {
        rc = RunRaw(pcm, opt, actual_rate, actual_chan);
    }

    snd_pcm_drain(pcm);
    fprintf(stderr, "[audio_test] final device state: %s\n",
            snd_pcm_state_name(snd_pcm_state(pcm)));
    snd_pcm_close(pcm);
    if (rc == 0) {
        fprintf(stderr,
                "[audio_test] DONE. If you heard nothing, check:\n"
                "  - DAC mute:   tinymix -D 2 'DAC Mute' 0\n"
                "  - volume:     tinymix -D 2 'DAC Digital Volume L/R' (e.g. 231)\n"
                "  - speaker amp / hardware wiring\n");
    }
    return rc;
}
