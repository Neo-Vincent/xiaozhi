#ifndef XIAOZHI_CLI_WAKE_WORD_H
#define XIAOZHI_CLI_WAKE_WORD_H

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace xzcli {

// Wake-word / keyword detection engine.
class WakeWordEngine {
public:
    using DetectedCallback = std::function<void(const std::string& wake_word)>;

    virtual ~WakeWordEngine() = default;

    // Initialize with model path. sample_rate is the mic sample rate (Hz).
    // keywords is a list of wake words (plain text, e.g.
    // {"天猫精灵","小爱同学"}); the app default comes from the config file.
    virtual bool Init(const std::string& model_path, int sample_rate,
                      const std::vector<std::string>& keywords = {"你好小智"}) = 0;

    // Set callback invoked when the wake word is detected.
    virtual void SetDetectedCallback(DetectedCallback cb) = 0;

    // Feed audio. data is interleaved mono int16 at the configured sample rate.
    virtual void Feed(const int16_t* data, size_t samples) = 0;

    // Reset detector state (e.g. after wake word fired).
    virtual void Reset() = 0;

    // Optional: whether the engine is available/loaded.
    virtual bool Available() const = 0;

    static std::unique_ptr<WakeWordEngine> Create();
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_WAKE_WORD_H
