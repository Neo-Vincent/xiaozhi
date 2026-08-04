// Standalone microphone capture test tool (ALSA only).
//
// Purpose: verify that the Phicomm R1 (or any ALSA device) can actually record
// audio, in isolation from the xiaozhi protocol / wake word / AEC stack. Shows
// live per-channel levels so a dead/silent mic is obvious, never blocks forever
// (poll() with a timeout), and writes a standard WAV for later analysis.
//
// Modes:
//   mic_test list                                   enumerate sound cards + PCM devices
//   mic_test probe [-i <dev>]                       dump capture capabilities (rates/chans/formats)
//   mic_test rec <out.wav> [-i <dev>] [-r <hz>] [-c <ch>] [-s <secs>] [-v] [-t <secs>]
//
// Options:
//   -i, --input <name>    ALSA capture device (default $XIAOZHI_ALSA_CAPTURE else "default")
//                         On the R1: plughw:1,0  (RK_MA4 / ES7243 mic array, 48 kHz)
//   -r, --rate <hz>       sample rate (default 48000)
//   -c, --channels <n>    channel count (default 1)
//   -s, --seconds <secs>  record length (default 5; 0 = run until Ctrl-C)
//   -t, --timeout <secs>  poll timeout before declaring the device stalled (default 3)
//   -v, --verbose         print every level update instead of a compact bar
//
// Exit codes:
//   0  recorded (may still be silence - check the level report)
//   1  usage / open / configure error
//   2  device opened but produced no data before the timeout (stalled)
//
// On the R1, run r1-setup-audio.sh first, then:
//   mic_test rec /data/local/tmp/mic.wav -i plughw:1,0 -r 48000 -c 2 -b 32 -B -s 10
#include <alsa/asoundlib.h>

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
    std::string input;
    std::string file;
    int rate = 48000;
    int channels = 1;
    int seconds = 5;
    int timeout_secs = 3;
    int bits = 16;  // 16 or 32
    bool blocking = false;  // use blocking reads instead of poll()
    bool verbose = false;
};

void Usage(const char* prog) {
    fprintf(stderr,
        "Usage:\n"
        "  %s list\n"
        "  %s probe [-i <dev>]\n"
        "  %s rec <out.wav> [-i <dev>] [-r <hz>] [-c <ch>] [-s <secs>] [-t <secs>] [-b <16|32>] [-B] [-v]\n"
        "\n"
        "  -i, --input <name>   ALSA capture device (default $XIAOZHI_ALSA_CAPTURE or 'default')\n"
        "                       R1: -i plughw:1,0  (RK_MA4 / ES7243 mic array)\n"
        "  -r, --rate <hz>      sample rate (default 48000)\n"
        "  -c, --channels <n>   channel count (default 1)\n"
        "  -s, --seconds <secs> record length (default 5; 0 = until Ctrl-C)\n"
        "  -t, --timeout <secs> poll timeout to detect a stalled device (default 3)\n"
        "  -b, --bits <16|32>   sample width (default 16; the R1 mic array uses 32)\n"
        "  -B, --blocking       use blocking reads (some R1 capture paths never signal poll())\n"
        "  -v, --verbose        verbose per-block levels\n"
        "  -h, --help\n",
        prog, prog, prog);
}

std::string DefaultCapture() {
    const char* env = getenv("XIAOZHI_ALSA_CAPTURE");
    if (env != nullptr && *env != '\0') {
        return env;
    }
    return "default";
}

// ---------------------------------------------------------------------------
// list / probe
// ---------------------------------------------------------------------------

int ListDevices() {
    int card = -1;
    if (snd_card_next(&card) < 0) {
        fprintf(stderr, "[mic_test] snd_card_next failed\n");
        return 1;
    }
    if (card == -1) {
        fprintf(stderr, "[mic_test] no sound cards found\n");
        return 1;
    }
    while (card >= 0) {
        char ctl_name[16];
        snprintf(ctl_name, sizeof(ctl_name), "hw:%d", card);
        snd_ctl_t* ctl = nullptr;
        if (snd_ctl_open(&ctl, ctl_name, 0) == 0) {
            snd_ctl_card_info_t* info = nullptr;
            snd_ctl_card_info_alloca(&info);
            snd_ctl_card_info(ctl, info);
            fprintf(stderr, "card %d: %s (%s)\n", card,
                    snd_ctl_card_info_get_name(info),
                    snd_ctl_card_info_get_id(info));
            int dev = -1;
            while (snd_ctl_pcm_next_device(ctl, &dev) == 0 && dev >= 0) {
                for (int stream = 0; stream < 2; stream++) {
                    snd_pcm_info_t* pcm_info = nullptr;
                    snd_pcm_info_alloca(&pcm_info);
                    snd_pcm_info_set_device(pcm_info, static_cast<unsigned>(dev));
                    snd_pcm_info_set_subdevice(pcm_info, 0);
                    snd_pcm_info_set_stream(
                        pcm_info, stream == 0 ? SND_PCM_STREAM_CAPTURE
                                              : SND_PCM_STREAM_PLAYBACK);
                    if (snd_ctl_pcm_info(ctl, pcm_info) == 0) {
                        fprintf(stderr, "  %s: %s  \"%s\"\n",
                                stream == 0 ? "capture" : "playback",
                                snd_pcm_info_get_name(pcm_info),
                                snd_pcm_info_get_id(pcm_info));
                    }
                }
            }
            snd_ctl_close(ctl);
        }
        if (snd_card_next(&card) < 0) break;
    }
    return 0;
}

int ProbeCapture(const std::string& device) {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, device.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (rc < 0) {
        fprintf(stderr, "[mic_test] open capture %s failed: %s\n",
                device.c_str(), snd_strerror(rc));
        return 1;
    }
    snd_pcm_hw_params_t* params = nullptr;
    snd_pcm_hw_params_alloca(&params);
    if (snd_pcm_hw_params_any(pcm, params) < 0) {
        fprintf(stderr, "[mic_test] cannot get hw params for %s\n", device.c_str());
        snd_pcm_close(pcm);
        return 1;
    }
    unsigned int rmin = 0, rmax = 0;
    snd_pcm_hw_params_get_rate_min(params, &rmin, nullptr);
    snd_pcm_hw_params_get_rate_max(params, &rmax, nullptr);
    unsigned int cmin = 0, cmax = 0;
    snd_pcm_hw_params_get_channels_min(params, &cmin);
    snd_pcm_hw_params_get_channels_max(params, &cmax);
    fprintf(stderr, "[mic_test] %s (capture):\n", device.c_str());
    fprintf(stderr, "  rate:     %u - %u Hz\n", rmin, rmax);
    fprintf(stderr, "  channels: %u - %u\n", cmin, cmax);
    snd_pcm_format_mask_t* mask = nullptr;
    snd_pcm_format_mask_alloca(&mask);
    snd_pcm_hw_params_get_format_mask(params, mask);
    fprintf(stderr, "  formats:");
    for (int f = 0; f <= SND_PCM_FORMAT_LAST; f++) {
        if (snd_pcm_format_mask_test(mask, static_cast<snd_pcm_format_t>(f))) {
            fprintf(stderr, " %s", snd_pcm_format_name(static_cast<snd_pcm_format_t>(f)));
        }
    }
    fprintf(stderr, "\n");
    snd_pcm_close(pcm);
    return 0;
}

// ---------------------------------------------------------------------------
// rec
// ---------------------------------------------------------------------------

// Open the capture device at (rate, channels) S16_LE or S32_LE interleaved,
// falling back through common rates. Returns the actual rate via *actual_rate.
// In blocking mode the PCM stays blocking (no poll()); otherwise it is switched
// to non-blocking so we can poll() it.
bool OpenCapture(const std::string& dev, int pref_rate, int channels, int bits,
                 bool blocking, int& actual_rate, snd_pcm_t** pcm_out) {
    snd_pcm_t* pcm = nullptr;
    int rc = snd_pcm_open(&pcm, dev.c_str(), SND_PCM_STREAM_CAPTURE, 0);
    if (rc < 0) {
        fprintf(stderr, "[mic_test] open capture %s failed: %s\n",
                dev.c_str(), snd_strerror(rc));
        return false;
    }
    snd_pcm_format_t fmt = (bits == 32) ? SND_PCM_FORMAT_S32_LE
                                        : SND_PCM_FORMAT_S16_LE;
    static const int kFallbacks[] = {48000, 44100, 32000, 24000, 16000, 8000};
    bool ok = false;
    int chosen = pref_rate;
    for (int attempt = 0; attempt <= 6 && !ok; attempt++) {
        int rate = (attempt == 0) ? pref_rate : kFallbacks[attempt - 1];
        snd_pcm_hw_params_t* params = nullptr;
        snd_pcm_hw_params_alloca(&params);
        if (snd_pcm_hw_params_any(pcm, params) < 0) continue;
        if (snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED) < 0)
            continue;
        if (snd_pcm_hw_params_set_format(pcm, params, fmt) < 0) continue;
        if (snd_pcm_hw_params_set_channels(pcm, params, static_cast<unsigned>(channels)) < 0)
            continue;
        unsigned rate_val = static_cast<unsigned>(rate);
        if (snd_pcm_hw_params_set_rate_near(pcm, params, &rate_val, nullptr) < 0)
            continue;
        if (snd_pcm_hw_params(pcm, params) < 0) continue;
        chosen = static_cast<int>(rate_val);
        ok = true;
    }
    if (!ok) {
        fprintf(stderr, "[mic_test] cannot configure %s (%d-bit) at any common rate\n",
                dev.c_str(), bits);
        snd_pcm_close(pcm);
        return false;
    }
    if (!blocking) {
        snd_pcm_nonblock(pcm, 1);
    }
    *pcm_out = pcm;
    actual_rate = chosen;
    return true;
}
// Compute peak and RMS per channel over `frames` frames of interleaved data.
// Bytes per sample is 2 (S16) or 4 (S32); S32 is right-justified and shifted
// down to 16-bit range for the level meter.
void Levels(const uint8_t* data, size_t frames, int channels, int bytes,
            std::vector<int>& peak, std::vector<int>& rms) {
    peak.assign(static_cast<size_t>(channels), 0);
    rms.assign(static_cast<size_t>(channels), 0);
    if (channels <= 0) return;
    std::vector<int64_t> sumsq(static_cast<size_t>(channels), 0);
    for (size_t i = 0; i < frames; i++) {
        int32_t v = 0;
        if (bytes == 4) {
            int32_t raw;
            std::memcpy(&raw, data + i * static_cast<size_t>(channels) * 4, 4);
            v = raw >> 16;  // right-justified 32-bit -> 16-bit range
        } else {
            int16_t raw;
            std::memcpy(&raw, data + i * static_cast<size_t>(channels) * 2, 2);
            v = raw;
        }
        int ch = static_cast<int>(i % static_cast<size_t>(channels));
        int a = v < 0 ? -v : v;
        if (a > peak[static_cast<size_t>(ch)]) {
            peak[static_cast<size_t>(ch)] = a;
        }
        sumsq[static_cast<size_t>(ch)] += static_cast<int64_t>(v) * v;
    }
    size_t per_ch = frames / static_cast<size_t>(channels);
    for (int c = 0; c < channels; c++) {
        if (per_ch > 0) {
            rms[static_cast<size_t>(c)] = static_cast<int>(
                std::sqrt(static_cast<double>(sumsq[static_cast<size_t>(c)]) /
                          static_cast<double>(per_ch)));
        }
    }
}

void PrintLevels(const Options& opt, const std::vector<int>& peak,
                 const std::vector<int>& rms, size_t bytes_read) {
    if (opt.verbose) {
        fprintf(stderr, "[mic_test] block=%zu bytes, peak/rms:",
                static_cast<size_t>(bytes_read));
        for (size_t c = 0; c < peak.size(); c++) {
            fprintf(stderr, " ch%zu=%d/%d", c, peak[c], rms[c]);
        }
        fprintf(stderr, "\n");
        return;
    }
    // Compact VU bar. ~40 dB of useful range: 0..40 == -96..0 dBFS on a log scale.
    for (size_t c = 0; c < peak.size(); c++) {
        if (c == 0) fprintf(stderr, "[mic_test] ");
        double db = 20.0 * std::log10((static_cast<double>(peak[c]) + 1.0) / 32768.0);
        int bars = static_cast<int>((db + 96.0) / 2.4);  // 0..40
        if (bars < 0) bars = 0;
        if (bars > 40) bars = 40;
        char line[96];
        int n = 0;
        n += snprintf(line + n, sizeof(line) - n, "ch%zu %5d ", c, peak[c]);
        for (int b = 0; b < bars && n < static_cast<int>(sizeof(line)) - 1; b++) {
            line[n++] = '#';
        }
        for (int b = bars; b < 40 && n < static_cast<int>(sizeof(line)) - 1; b++) {
            line[n++] = '.';
        }
        line[n] = '\0';
        fprintf(stderr, "%s\n", line);
    }
}

bool WriteWavHeader(FILE* f, int rate, int channels, int bits) {
    struct WavHeader {
        char riff[4];
        uint32_t riff_size;
        char wave[4];
        char fmt[4];
        uint32_t fmt_size;
        uint16_t audio_fmt;
        uint16_t channels;
        uint32_t sample_rate;
        uint32_t byte_rate;
        uint16_t block_align;
        uint16_t bits;
        char data[4];
        uint32_t data_size;
    } hdr;
    std::memset(&hdr, 0, sizeof(hdr));
    std::memcpy(hdr.riff, "RIFF", 4);
    hdr.riff_size = 36;  // patched at close
    std::memcpy(hdr.wave, "WAVE", 4);
    std::memcpy(hdr.fmt, "fmt ", 4);
    hdr.fmt_size = 16;
    hdr.audio_fmt = 1;  // PCM
    hdr.channels = static_cast<uint16_t>(channels);
    hdr.sample_rate = static_cast<uint32_t>(rate);
    int bytes = bits / 8;
    hdr.byte_rate = static_cast<uint32_t>(rate) * channels * bytes;
    hdr.block_align = static_cast<uint16_t>(channels * bytes);
    hdr.bits = static_cast<uint16_t>(bits);
    std::memcpy(hdr.data, "data", 4);
    hdr.data_size = 0;
    return fwrite(&hdr, 1, sizeof(hdr), f) == sizeof(hdr);
}

void PatchWavSize(FILE* f, size_t data_bytes) {
    if (fseek(f, 4, SEEK_SET) == 0) {
        uint32_t sz = static_cast<uint32_t>(36 + data_bytes);
        fwrite(&sz, 1, 4, f);
    }
    if (fseek(f, 40, SEEK_SET) == 0) {
        uint32_t sz = static_cast<uint32_t>(data_bytes);
        fwrite(&sz, 1, 4, f);
    }
}

int RunRec(const Options& opt) {
    std::string dev = opt.input.empty() ? DefaultCapture() : opt.input;
    snd_pcm_t* pcm = nullptr;
    int actual_rate = 0;
    const int bytes = opt.bits / 8;
    if (!OpenCapture(dev, opt.rate, opt.channels, opt.bits, opt.blocking,
                     actual_rate, &pcm)) {
        return 1;
    }

    // Period size ~ 100ms at the actual rate.
    const size_t kChunk = static_cast<size_t>(actual_rate) / 10;
    std::vector<uint8_t> buf(kChunk * static_cast<size_t>(opt.channels) *
                             static_cast<size_t>(bytes));

    FILE* out = nullptr;
    if (!opt.file.empty()) {
        out = fopen(opt.file.c_str(), "wb");
        if (out == nullptr) {
            fprintf(stderr, "[mic_test] cannot open %s for writing\n",
                    opt.file.c_str());
            snd_pcm_close(pcm);
            return 1;
        }
        if (!WriteWavHeader(out, actual_rate, opt.channels, opt.bits)) {
            fprintf(stderr, "[mic_test] wav header write failed\n");
            fclose(out);
            snd_pcm_close(pcm);
            return 1;
        }
    }

    int64_t want = (opt.seconds > 0) ? static_cast<int64_t>(opt.seconds) * actual_rate
                                     : -1;  // -1 = unlimited
    int64_t got = 0;
    int64_t silent_blocks = 0, blocks = 0;
    int64_t total_peak = 0, total_rms_sum = 0;
    int stall_warns = 0;

    fprintf(stderr,
            "[mic_test] recording %s from %s @ %d Hz, %d ch, %d-bit (%d s)...\n",
            opt.file.empty() ? "(levels only)" : opt.file.c_str(),
            dev.c_str(), actual_rate, opt.channels, opt.bits, opt.seconds);
    snd_pcm_prepare(pcm);

    while (want < 0 || got < want) {
        if (!opt.blocking) {
            // poll with timeout so a dead device never hangs us.
            struct pollfd pfds[16];
            int nfds = snd_pcm_poll_descriptors(pcm, pfds, 16);
            if (nfds <= 0) {
                fprintf(stderr, "[mic_test] poll_descriptors failed\n");
                break;
            }
            int prc = poll(pfds, static_cast<nfds_t>(nfds),
                           opt.timeout_secs * 1000);
            if (prc == 0) {
                stall_warns++;
                fprintf(stderr, "[mic_test] WARNING: no capture data for %d s "
                                "(device stalled? clock/codec not running?)\n",
                        opt.timeout_secs);
                if (stall_warns >= 3) {
                    fprintf(stderr, "[mic_test] device produced no data; aborting\n");
                    break;
                }
                continue;
            }
            if (prc < 0) {
                fprintf(stderr, "[mic_test] poll error: %s\n", strerror(errno));
                break;
            }
        }
        snd_pcm_sframes_t n = snd_pcm_readi(pcm, buf.data(), kChunk);
        if (n < 0) {
            if (!opt.blocking && (n == -EAGAIN)) {
                continue;  // retry poll
            }
            if (n == -EPIPE) {
                snd_pcm_prepare(pcm);
                continue;
            }
            fprintf(stderr, "[mic_test] capture error: %s\n",
                    snd_strerror(static_cast<int>(n)));
            break;
        }
        if (n == 0) {
            continue;
        }
        size_t frames = static_cast<size_t>(n);

        std::vector<int> peak, rms;
        Levels(buf.data(), frames, opt.channels, bytes, peak, rms);
        blocks++;
        bool silent = true;
        for (int v : peak) {
            if (v > 100) silent = false;
            if (v > total_peak) total_peak = v;
        }
        for (int v : rms) total_rms_sum += v;
        if (silent) silent_blocks++;
        if (blocks % 5 == 1 || opt.verbose || silent) {
            PrintLevels(opt, peak, rms,
                        frames * static_cast<size_t>(opt.channels) *
                            static_cast<size_t>(bytes));
        }

        if (out != nullptr) {
            fwrite(buf.data(), static_cast<size_t>(bytes) *
                                   static_cast<size_t>(opt.channels),
                   frames, out);
        }
        got += n;
    }

    if (out != nullptr) {
        long pos = ftell(out);
        PatchWavSize(out, pos > 44 ? static_cast<size_t>(pos - 44) : 0);
        fclose(out);
    }
    snd_pcm_close(pcm);

    fprintf(stderr,
            "[mic_test] done: %lld frames, peak=%lld, avg-rms/ch=%lld, "
            "silent-blocks=%lld/%lld\n",
            static_cast<long long>(got), static_cast<long long>(total_peak),
            blocks > 0 ? static_cast<long long>(total_rms_sum / blocks) : 0,
            static_cast<long long>(silent_blocks),
            static_cast<long long>(blocks));
    if (stall_warns >= 3) {
        return 2;
    }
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
        } else if (a == "-i" || a == "--input") {
            const char* v = next("input");
            if (!v) return 1;
            opt.input = v;
        } else if (a == "-r" || a == "--rate") {
            const char* v = next("rate");
            if (!v) return 1;
            opt.rate = std::atoi(v);
        } else if (a == "-c" || a == "--channels") {
            const char* v = next("channels");
            if (!v) return 1;
            opt.channels = std::atoi(v);
        } else if (a == "-b" || a == "--bits") {
            const char* v = next("bits");
            if (!v) return 1;
            opt.bits = std::atoi(v);
        } else if (a == "-B" || a == "--blocking") {
            opt.blocking = true;
        } else if (a == "-s" || a == "--seconds") {
            const char* v = next("seconds");
            if (!v) return 1;
            opt.seconds = std::atoi(v);
        } else if (a == "-t" || a == "--timeout") {
            const char* v = next("timeout");
            if (!v) return 1;
            opt.timeout_secs = std::atoi(v);
        } else if (a == "-v" || a == "--verbose") {
            opt.verbose = true;
        } else if (opt.mode == "rec") {
            opt.file = a;
        } else {
            fprintf(stderr, "unknown option: %s\n", a.c_str());
            return 1;
        }
    }

    if (opt.mode == "list") {
        return ListDevices();
    }
    if (opt.mode == "probe") {
        return ProbeCapture(opt.input.empty() ? DefaultCapture() : opt.input);
    }
    if (opt.mode == "rec") {
        if (opt.channels < 1 || opt.channels > 16) {
            fprintf(stderr, "[mic_test] channels must be 1..16\n");
            return 1;
        }
        if (opt.bits != 16 && opt.bits != 32) {
            fprintf(stderr, "[mic_test] bits must be 16 or 32\n");
            return 1;
        }
        return RunRec(opt);
    }

    fprintf(stderr, "unknown mode: %s\n", opt.mode.c_str());
    Usage(argv[0]);
    return 1;
}
