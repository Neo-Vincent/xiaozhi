// AEC echo-path calibration tool (Android APK).
//
// Plays a periodic test burst through the SAME OpenSL ES playback path the
// engine uses (16k -> 44.1k speaker), records the raw mic (no AEC), and finds
// the echo-path delay by folding the capture over the burst period and
// cross-correlating with the burst template. Reports the delay (ms) and echo
// level at several playback volumes, so the engine's `aec_render_delay_ms`
// can be set to the measured value.
#include <jni.h>

#include <android/log.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#include "audio_io.h"

#define LOG_TAG "AecCalib"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

namespace {

using xzcli::AudioIO;

constexpr int kSampleRate = 16000;
constexpr int kFrameSamples = 960;  // 60 ms
constexpr int kPlaybackRate = 44100;

// Period of the test burst (~1.98 s) and burst length (100 ms). The period must
// be longer than the maximum expected echo-path delay so the cross-correlation
// peak is unambiguous. Multiple of the frame size so playback stays aligned.
constexpr int kPeriod = 960 * 33;   // 31680 samples ~= 1.98 s
constexpr int kBurst = 1600;        // 100 ms of noise, rest of period is silence

std::atomic<bool> g_running{false};
std::thread g_thread;

std::mutex g_mutex;
std::vector<int16_t> g_capture;  // raw mic samples, rolling
std::vector<int16_t> g_tx(kPeriod, 0);  // periodic test signal

void CaptureCb(const int16_t* data, size_t samples) {
    if (!g_running.load()) {
        return;
    }
    std::lock_guard<std::mutex> lock(g_mutex);
    const size_t max = static_cast<size_t>(kPeriod) * 6;
    if (g_capture.size() + samples > max) {
        g_capture.erase(g_capture.begin(),
                        g_capture.begin() + (g_capture.size() + samples - max));
    }
    g_capture.insert(g_capture.end(), data, data + samples);
}

// Fold the last `nperiods` full periods of the capture into one period and
// cross-correlate with the burst template. Returns the peak lag (samples) and
// the correlation peak value.
void MeasureOnce(int volume, int& delay_ms, double& echo_peak, bool& valid) {
    delay_ms = 0;
    echo_peak = 0.0;
    valid = false;

    std::vector<int16_t> capture;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        capture = g_capture;
    }
    if (capture.size() < static_cast<size_t>(kPeriod) * 2) {
        return;
    }

    const int nperiods =
        static_cast<int>((capture.size() - 1) / kPeriod);
    std::vector<double> fold(kPeriod, 0.0);
    for (int p = 0; p < nperiods; p++) {
        const size_t start = capture.size() - (p + 1) * static_cast<size_t>(kPeriod);
        for (int i = 0; i < kPeriod; i++) {
            fold[i] += static_cast<double>(capture[start + i]);
        }
    }
    for (int i = 0; i < kPeriod; i++) {
        fold[i] /= static_cast<double>(nperiods);
    }

    // Cross-correlate folded signal with the burst template.
    double best = 0.0;
    int bestlag = 0;
    for (int lag = 0; lag < kPeriod; lag++) {
        double c = 0.0;
        for (int i = 0; i < kBurst; i++) {
            c += fold[(lag + i) % kPeriod] * static_cast<double>(g_tx[i]);
        }
        if (c > best) {
            best = c;
            bestlag = lag;
        }
    }

    // Echo level: RMS of the burst region at the peak lag.
    double sum_sq = 0.0;
    int cnt = 0;
    for (int i = 0; i < kBurst; i++) {
        sum_sq += fold[(bestlag + i) % kPeriod] * fold[(bestlag + i) % kPeriod];
        cnt++;
    }
    double burst_rms = std::sqrt(sum_sq / cnt);

    // Validity: the correlation peak must stand well above the median level
    // (otherwise the speaker echo is too weak / speaker off).
    std::vector<double> mag(kPeriod);
    for (int i = 0; i < kPeriod; i++) {
        mag[i] = std::fabs(fold[i]);
    }
    std::sort(mag.begin(), mag.end());
    const double median = mag[kPeriod / 2];
    const double peak_abs = std::fabs(fold[bestlag]);

    delay_ms = static_cast<int>((static_cast<long long>(bestlag) * 1000) / kSampleRate);
    echo_peak = burst_rms;
    valid = (peak_abs > median * 4.0) && (best > 0.0);
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_xiaozhi_aecalib_MainActivity_startMeasure(JNIEnv* env, jclass) {
    (void)env;
    if (g_running.load()) {
        LOGI("measurement already running");
        return;
    }

    // Generate the periodic test burst: 100 ms of pseudo-random noise at the
    // start of each 2 s period, silence elsewhere.
    unsigned seed = 12345;
    for (int i = 0; i < kBurst; i++) {
        // rand() -> [-12000, 12000], loud but under full scale.
        g_tx[i] = static_cast<int16_t>((rand_r(&seed) % 24001) - 12000);
    }

    g_running.store(true);
    g_thread = std::thread([]() {
        auto audio = xzcli::CreateAudioIO();
        audio->SetPlaybackRate(kPlaybackRate);
        if (!audio->Init(kSampleRate, kFrameSamples)) {
            LOGI("audio init failed");
            g_running.store(false);
            return;
        }
        audio->SetCaptureCallback(&CaptureCb);
        if (!audio->Start()) {
            LOGI("audio start failed");
            g_running.store(false);
            return;
        }

        const int volumes[] = {20, 40, 60, 80, 100};
        for (int vol : volumes) {
            audio->SetVolume(vol);
            audio->FlushPlayback();
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                g_capture.clear();
            }

            // Play the periodic burst for ~6 s (3 periods) at this volume.
            // Feed frame-by-frame: OpenSlAudioIO::Play() backs up at max_pending
            // (a few frames) and blocks when full, so it must be fed in small
            // chunks (like the engine does for TTS), never the whole period.
            const auto start = std::chrono::steady_clock::now();
            constexpr auto kDuration = std::chrono::seconds(6);
            size_t off = 0;
            while (std::chrono::steady_clock::now() - start < kDuration && g_running.load()) {
                audio->Play(g_tx.data() + off, static_cast<size_t>(kFrameSamples));
                off = (off + kFrameSamples) % kPeriod;
            }
            audio->FlushPlayback();

            int delay_ms = 0;
            double echo_peak = 0.0;
            bool valid = false;
            MeasureOnce(vol, delay_ms, echo_peak, valid);
            LOGI("volume=%d%% delay=%dms echo_peak=%.1f valid=%d", vol, delay_ms,
                 echo_peak, valid ? 1 : 0);
        }

        audio->Stop();
        g_running.store(false);
        LOGI("measurement done");
    });
    g_thread.detach();
}

JNIEXPORT void JNICALL
Java_com_xiaozhi_aecalib_MainActivity_stopMeasure(JNIEnv* env, jclass) {
    (void)env;
    g_running.store(false);
}

}  // extern "C"
