#include "aec_calib.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace xzcli {

namespace {
constexpr int kSampleRate = 16000;
constexpr int kFrameSamples = 960;  // 60 ms

// Period of the test burst (~1.98 s) and burst length (100 ms). The period must
// be longer than the maximum expected echo-path delay so the cross-correlation
// peak is unambiguous. Multiple of the frame size so playback stays aligned.
constexpr int kPeriod = 960 * 33;   // 31680 samples ~= 1.98 s
constexpr int kBurst = 1600;        // 100 ms of noise, rest of period is silence

// Minimum playback duration per calibration run.
constexpr auto kRunDuration = std::chrono::seconds(6);
}  // namespace

AecCalibrator::AecCalibrator(AudioIO* audio) : audio_(audio) {
    tx_.assign(kPeriod, 0);
    unsigned seed = 12345;
    for (int i = 0; i < kBurst; i++) {
        tx_[i] = static_cast<int16_t>((rand_r(&seed) % 24001) - 12000);
    }
}

AecCalibrator::~AecCalibrator() {
    running_.store(false);
    cv_.notify_all();
    if (thread_.joinable()) {
        thread_.join();
    }
}

bool AecCalibrator::Start(int volume) {
    if (running_.load()) {
        return false;
    }
    if (audio_ == nullptr) {
        return false;
    }
    result_ms_.store(-1);
    done_.store(false);
    running_.store(true);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capture_.clear();
    }
    thread_ = std::thread(&AecCalibrator::Run, this, volume);
    return true;
}

void AecCalibrator::OnCapture(const int16_t* data, size_t samples) {
    if (!running_.load() || data == nullptr || samples == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t max = static_cast<size_t>(kPeriod) * 6;
    if (capture_.size() + samples > max) {
        capture_.erase(capture_.begin(),
                       capture_.begin() + (capture_.size() + samples - max));
    }
    capture_.insert(capture_.end(), data, data + samples);
}

void AecCalibrator::Run(int volume) {
    if (audio_ != nullptr) {
        audio_->SetVolume(volume);
        audio_->FlushPlayback();
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capture_.clear();
    }

    // Play the periodic burst for ~6 s (3 periods), frame by frame (the OpenSL
    // backend blocks Play() when its buffer is full, so feed in small chunks).
    const auto start = std::chrono::steady_clock::now();
    size_t off = 0;
    while (std::chrono::steady_clock::now() - start < kRunDuration && running_.load()) {
        if (audio_ != nullptr) {
            audio_->Play(tx_.data() + off, static_cast<size_t>(kFrameSamples));
        }
        off = (off + kFrameSamples) % kPeriod;
    }
    if (audio_ != nullptr) {
        audio_->FlushPlayback();
    }

    Compute();

    done_.store(true);
    running_.store(false);
    cv_.notify_all();
}

void AecCalibrator::Compute() {
    std::vector<int16_t> capture;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        capture = capture_;
    }
    if (capture.size() < static_cast<size_t>(kPeriod) * 2) {
        return;  // result_ms_ stays -1
    }

    const int nperiods = static_cast<int>((capture.size() - 1) / kPeriod);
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

    double best = 0.0;
    int bestlag = 0;
    for (int lag = 0; lag < kPeriod; lag++) {
        double c = 0.0;
        for (int i = 0; i < kBurst; i++) {
            c += fold[(lag + i) % kPeriod] * static_cast<double>(tx_[i]);
        }
        if (c > best) {
            best = c;
            bestlag = lag;
        }
    }

    // Validity: the peak must stand well above the median signal level, or the
    // echo is too weak / the speaker is off.
    std::vector<double> mag(kPeriod);
    for (int i = 0; i < kPeriod; i++) {
        mag[i] = std::fabs(fold[i]);
    }
    std::sort(mag.begin(), mag.end());
    const double median = mag[kPeriod / 2];
    const double peak_abs = std::fabs(fold[bestlag]);

    if (best > 0.0 && peak_abs > median * 4.0) {
        result_ms_.store(
            static_cast<int>((static_cast<long long>(bestlag) * 1000) / kSampleRate));
    }
}

int AecCalibrator::WaitResult(int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this]() { return done_.load(); })) {
        return -1;
    }
    return result_ms_.load();
}

}  // namespace xzcli
