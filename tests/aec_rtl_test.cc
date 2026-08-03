// AEC on-device test: read a tinycap 48kHz-stereo raw capture of the speaker
// echo, feed the reference (440Hz tone, 16k mono) through AEC3 render, and
// measure echo suppression (ERLE).
#include <cstdio>
#include <cstring>
#include <vector>
#include <cmath>

#include "aec.h"
#include "resampler.h"

using namespace xzcli;

static bool ReadTinycap(const char* path, std::vector<int16_t>& left_mono) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::vector<uint8_t> buf((size_t)size);
    if (fread(buf.data(), 1, buf.size(), f) != buf.size()) { fclose(f); return false; }
    fclose(f);
    size_t n = (buf.size() - 44) / 2;
    if (n < 2) return false;
    // Interleaved stereo: average L/R into mono.
    left_mono.resize(n / 2);
    for (size_t i = 0; i < n / 2; i++) {
        int32_t l = (int16_t)(uint16_t)(buf[44+4*i]) | ((int32_t)(int16_t)(uint16_t)(buf[44+4*i+1]) << 8);
        int32_t r = (int16_t)(uint16_t)(buf[44+4*i+2]) | ((int32_t)(int16_t)(uint16_t)(buf[44+4*i+3]) << 8);
        left_mono[i] = (int16_t)((l + r) / 2);
    }
    return true;
}

static bool ReadRaw16k(const char* path, std::vector<int16_t>& out) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize((size_t)size / 2);
    if (fread(out.data(), 2, out.size(), f) != out.size()) { fclose(f); return false; }
    fclose(f);
    return true;
}

static double Rms(const std::vector<int16_t>& v, size_t from, size_t to) {
    if (to <= from || v.empty()) return 0;
    double s = 0;
    for (size_t i = from; i < to; i++) s += (double)v[i] * v[i];
    return sqrt(s / (to - from));
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: %s <echo_cap.raw> <ref16k.raw>\n", argv[0]);
        return 1;
    }
    std::vector<int16_t> mic48, ref16;
    if (!ReadTinycap(argv[1], mic48)) { fprintf(stderr, "cannot read %s\n", argv[1]); return 1; }
    if (!ReadRaw16k(argv[2], ref16)) { fprintf(stderr, "cannot read %s\n", argv[2]); return 1; }

    // Downsample mic 48k -> 16k.
    Resampler rs;
    rs.Configure(48000, 16000);
    std::vector<int16_t> mic16;
    rs.Process(mic48.data(), mic48.size(), mic16);

    Aec aec;
    if (!aec.Init(16000, 10)) { fprintf(stderr, "AEC init failed\n"); return 1; }

    size_t n = std::min(mic16.size(), ref16.size());
    n -= n % aec.frame_samples();
    std::vector<int16_t> out = mic16;
    for (size_t i = 0; i + aec.frame_samples() <= n; i += aec.frame_samples()) {
        aec.ProcessRender(ref16.data() + i, aec.frame_samples());
        aec.ProcessCapture(out.data() + i, aec.frame_samples());
    }

    double in_rms = Rms(mic16, 0, n);
    double out_rms = Rms(out, 0, n);
    double erle = 20 * log10((in_rms + 1e-6) / (out_rms + 1e-6));
    fprintf(stderr, "input RMS=%.1f  output RMS=%.1f  ERLE=%.1f dB\n", in_rms, out_rms, erle);

    // Also measure on the echo region only (frames where tone present).
    // Find the loudest 200ms window in input.
    size_t win = 3200;  // 200ms @16k
    double best = 0; size_t best_at = 0;
    for (size_t i = 0; i + win < n; i += 160) {
        double r = Rms(mic16, i, i + win);
        if (r > best) { best = r; best_at = i; }
    }
    double in_echo = Rms(mic16, best_at, best_at + win);
    double out_echo = Rms(out, best_at, best_at + win);
    double erle_echo = 20 * log10((in_echo + 1e-6) / (out_echo + 1e-6));
    fprintf(stderr, "echo region @%zu ms: in RMS=%.1f out RMS=%.1f ERLE=%.1f dB\n",
            best_at / 16, in_echo, out_echo, erle_echo);
    printf("ERLE_ECHO=%.1f dB\n", erle_echo);
    return 0;
}
