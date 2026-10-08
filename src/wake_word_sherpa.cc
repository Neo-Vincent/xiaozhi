#include "wake_word.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "sherpa-onnx/c-api/c-api.h"

namespace xzcli {

namespace {

// Resolve the model file name to use for this KWS model. The 2024 wenetspeech
// model ships `*-epoch-12-avg-2-chunk-16-left-64{,.int8}.onnx`; the 2025
// zh-en model ships `*-epoch-13-avg-2-chunk-{8,16}-left-64{,.int8}.onnx`.
// Probe candidates in order and return the first existing file.
std::string PickModelFile(const std::string& model_dir,
                          const std::vector<std::string>& candidates) {
    for (const auto& name : candidates) {
        const std::string path = model_dir + "/" + name;
        FILE* f = std::fopen(path.c_str(), "rb");
        if (f != nullptr) {
            std::fclose(f);
            return path;
        }
    }
    return model_dir + "/" + candidates.front();
}

}  // namespace

// Convert a Chinese (or plain-text) wake word to the pinyin token format used
// by the wenetspeech zipformer KWS model: space-separated pinyin phones plus
// "@display". If the word already contains '@' it is passed through unchanged.
//
// Only characters in the table are supported; unknown characters are skipped.
// The table covers pinyin tokens present in the model's tokens.txt.
static std::string ConvertWakeWordToPinyin(const std::string& word) {
    if (word.find('@') != std::string::npos) {
        return word + "\n";
    }
    // Syllable -> model token sequence. Uses tone-marked finals as in tokens.txt.
    static const struct { const char* han; const char* pinyin; } kMap[] = {
        {"你", "n ǐ"}, {"好", "h ǎo"}, {"小", "x iǎo"}, {"智", "zh ì"},
        {"志", "zh ì"},
        {"同", "t óng"}, {"学", "x ué"}, {"亮", "l iàng"}, {"醒", "x ǐng"},
        {"器", "q ì"}, {"音", "y īn"}, {"箱", "x iāng"}, {"天", "t iān"},
        {"猫", "m āo"}, {"精", "j īng"}, {"灵", "l íng"}, {"朋", "p éng"},
        {"友", "y ǒu"}, {"车", "ch ē"}, {"狗", "g ǒu"}, {"乐", "l è"},
        {"问", "w èn"}, {"军", "j ūn"}, {"哥", "g ē"}, {"西", "x ī"},
        {"意", "y ì"}, {"爱", "à i"}, {"阿", "ā"}, {"宝", "b ǎo"},
        {"贝", "b èi"}, {"拉", "l ā"}, {"哦", "ò"}, {"哈", "h ā"},
        {"喽", "l óu"}, {"啦", "l ā"}, {"米", "m ǐ"}, {"加", "j iā"},
    };
    std::string tokens;
    for (size_t i = 0; i + 2 < word.size(); i += 3) {
        std::string ch = word.substr(i, 3);
        for (const auto& e : kMap) {
            if (ch == e.han) {
                if (!tokens.empty()) tokens += " ";
                tokens += e.pinyin;
            }
        }
    }
    if (tokens.empty()) {
        tokens = "n ǐ h ǎo x iǎo zh ì";
    }
    return tokens + " @" + word + "\n";
}

// sherpa-onnx keyword spotter based wake-word engine.
class SherpaWakeWord : public WakeWordEngine {
public:
    SherpaWakeWord() = default;
    ~SherpaWakeWord() override {
        if (result_ != nullptr) {
            SherpaOnnxDestroyKeywordResult(result_);
            result_ = nullptr;
        }
        if (stream_ != nullptr) {
            SherpaOnnxDestroyOnlineStream(stream_);
            stream_ = nullptr;
        }
        if (spotter_ != nullptr) {
            SherpaOnnxDestroyKeywordSpotter(spotter_);
            spotter_ = nullptr;
        }
    }

    bool Init(const std::string& model_path, int sample_rate,
              const std::vector<std::string>& keywords = {"你好小智"}) override {
        sample_rate_ = sample_rate;
        // Probe for the newest model layout first (2025 zh-en: epoch-13).
        // Prefer chunk-16 (320 ms latency, higher accuracy) over chunk-8
        // (160 ms), then fall back to the 2024 wenetspeech (epoch-12,
        // chunk-16). The int8 encoder/joiner + fp32 decoder combo is used when
        // available (sherpa's recommended mix for KWS).
        const std::string enc = PickModelFile(
            model_path,
            {"encoder-epoch-13-avg-2-chunk-16-left-64.int8.onnx",
             "encoder-epoch-13-avg-2-chunk-8-left-64.int8.onnx",
             "encoder-epoch-12-avg-2-chunk-16-left-64.int8.onnx"});
        const std::string dec = PickModelFile(
            model_path,
            {"decoder-epoch-13-avg-2-chunk-16-left-64.onnx",
             "decoder-epoch-13-avg-2-chunk-8-left-64.onnx",
             "decoder-epoch-12-avg-2-chunk-16-left-64.onnx"});
        const std::string join = PickModelFile(
            model_path,
            {"joiner-epoch-13-avg-2-chunk-16-left-64.int8.onnx",
             "joiner-epoch-13-avg-2-chunk-8-left-64.int8.onnx",
             "joiner-epoch-12-avg-2-chunk-16-left-64.int8.onnx"});
        std::string tokens = model_path + "/tokens.txt";

        SherpaOnnxKeywordSpotterConfig config;
        memset(&config, 0, sizeof(config));
        config.feat_config.sample_rate = static_cast<int32_t>(sample_rate_);
        config.feat_config.feature_dim = 80;
        config.model_config.transducer.encoder = enc.c_str();
        config.model_config.transducer.decoder = dec.c_str();
        config.model_config.transducer.joiner = join.c_str();
        config.model_config.tokens = tokens.c_str();
        config.model_config.num_threads = 2;
        config.model_config.provider = "cpu";
        config.max_active_paths = 4;
        config.num_trailing_blanks = 1;
        config.keywords_score = 3.0f;
        config.keywords_threshold = 0.1f;

        // Wake words in pinyin token format (space-separated phones) with
        // "@display" text. The model is pinyin-tokenized, so Chinese keywords
        // must be converted (see ConvertWakeWordToPinyin below).
        std::string keyword_buf;
        if (keywords.empty()) {
            keyword_buf = "n ǐ h ǎo x iǎo zh ì @你好小智\n";
        } else {
            for (const auto& w : keywords) {
                std::string line = ConvertWakeWordToPinyin(w);
                if (!line.empty()) {
                    keyword_buf += line;
                }
            }
        }
        config.keywords_buf = keyword_buf.c_str();
        config.keywords_buf_size = static_cast<int32_t>(keyword_buf.size());

        spotter_ = SherpaOnnxCreateKeywordSpotter(&config);
        if (spotter_ == nullptr) {
            fprintf(stderr, "[wake] failed to create keyword spotter\n");
            return false;
        }
        stream_ = SherpaOnnxCreateKeywordStream(spotter_);
        if (stream_ == nullptr) {
            fprintf(stderr, "[wake] failed to create keyword stream\n");
            return false;
        }
        available_ = true;
        return true;
    }

    void SetDetectedCallback(DetectedCallback cb) override {
        detected_cb_ = std::move(cb);
    }

    void Feed(const int16_t* data, size_t samples) override {
        if (!available_ || stream_ == nullptr || data == nullptr || samples == 0) {
            return;
        }
        // Convert int16 PCM to float in [-1, 1].
        if (float_buf_.size() < samples) {
            float_buf_.resize(samples);
        }
        for (size_t i = 0; i < samples; i++) {
            float_buf_[i] = static_cast<float>(data[i]) / 32768.0f;
        }
        SherpaOnnxOnlineStreamAcceptWaveform(stream_, static_cast<int32_t>(sample_rate_),
                                             float_buf_.data(),
                                             static_cast<int32_t>(samples));
        if (SherpaOnnxIsKeywordStreamReady(spotter_, stream_)) {
            SherpaOnnxDecodeKeywordStream(spotter_, stream_);
            if (result_ != nullptr) {
                SherpaOnnxDestroyKeywordResult(result_);
                result_ = nullptr;
            }
            result_ = SherpaOnnxGetKeywordResult(spotter_, stream_);
            if (result_ != nullptr && result_->keyword != nullptr &&
                std::strlen(result_->keyword) > 0) {
                std::string ww = result_->keyword;
                size_t at = ww.find('@');
                if (at != std::string::npos) {
                    ww = ww.substr(at + 1);
                }
                if (detected_cb_) {
                    detected_cb_(ww);
                }
                // IMPORTANT: do NOT Reset() here. The sherpa-onnx keyword
                // spotter re-arms itself automatically after detecting the
                // keyword (it tracks trailing blanks and resets after ~1.5s of
                // silence, see keyword-spotter-transducer-impl DecodeStreams).
                // Calling Reset() immediately after a detection interrupts that
                // mechanism and the stream can never detect a SECOND keyword
                // (observed: only the first wake word ever fires). The caller
                // may still Reset() after a long idle gap, but the detection
                // path itself must leave the stream alone.
            }
        }
    }

    void Reset() override {
        if (stream_ != nullptr) {
            SherpaOnnxResetKeywordStream(spotter_, stream_);
        }
    }

    bool Available() const override { return available_; }

private:
    const SherpaOnnxKeywordSpotter* spotter_ = nullptr;
    const SherpaOnnxOnlineStream* stream_ = nullptr;
    const SherpaOnnxKeywordResult* result_ = nullptr;
    DetectedCallback detected_cb_;
    std::vector<float> float_buf_;
    int sample_rate_ = 0;
    bool available_ = false;
};

std::unique_ptr<WakeWordEngine> WakeWordEngine::Create() {
    return std::make_unique<SherpaWakeWord>();
}

}  // namespace xzcli
