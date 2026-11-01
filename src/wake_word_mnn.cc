// MNN-backed wake-word engine.
//
// Uses the kws_mnn port of sherpa-onnx's streaming zipformer keyword spotter
// (feature extraction + chunking + transducer decode + pinyin keyword matching)
// with the encoder/decoder/joiner exported to MNN instead of ONNX. This is the
// default KWS backend; it removes the onnxruntime dependency from the wake-word
// path (the neural Silero VAD still uses sherpa-onnx).
//
// `model_path` is a directory containing encoder-*.mnn, decoder-*.mnn,
// joiner-*.mnn and tokens.txt.
#include "wake_word.h"

#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "kws_mnn/kws.h"
#include "wake_word_keywords.h"

namespace xzcli {

namespace {

class MnnWakeWord : public WakeWordEngine {
public:
    ~MnnWakeWord() override = default;

    bool Init(const std::string& model_path, int sample_rate,
              const std::vector<std::string>& keywords = {"你好小智"}) override {
        if (sample_rate != 16000) {
            fprintf(stderr,
                    "[wake] MNN KWS expects a 16 kHz model; got %d Hz\n",
                    sample_rate);
        }
        // The MNN model is the pinyin-tokenized zipformer, exactly like the
        // sherpa-onnx one, so build the same "phones @display" keyword lines.
        std::string keyword_buf;
        if (keywords.empty()) {
            keyword_buf = ConvertWakeWordToPinyin("你好小智");
        } else {
            for (const auto& w : keywords) {
                keyword_buf += ConvertWakeWordToPinyin(w);
            }
        }

        kws::KwsConfig config;
        config.sample_rate = 16000;
        config.num_threads = 2;
        // Recall over precision, tuned for brisk speech: the decoder keeps 8
        // hypotheses (the exact pinyin chain survives even when the acoustic
        // model is unsure and a token would otherwise be pruned). The encoder
        // cost is unchanged; only the (cheap) joiner runs more paths, and the
        // KWS is VAD-gated so this only costs CPU while someone speaks.
        config.max_active_paths = 8;
        // Detection uses `num_trailing_blanks > config` (upstream sherpa
        // semantics), so 0 still needs one blank frame after the keyword,
        // while 1 would need two (~80 ms). Fast speakers who run straight into
        // the command never leave that 80 ms gap, so the wake word was dropped.
        config.num_trailing_blanks = 0;
        // A higher context-graph boost makes the wake word easier to spot on
        // the R1's quiet mic, at the cost of a slightly higher false-trigger
        // rate.
        config.keywords_score = 4.0f;
        config.keywords_threshold = 0.1f;

        if (!spotter_.Init(model_path, keyword_buf, config)) {
            fprintf(stderr, "[wake] MNN keyword spotter init failed: %s\n",
                    model_path.c_str());
            return false;
        }
        available_ = true;
        fprintf(stderr, "[wake] MNN keyword spotter ready: %s\n",
                model_path.c_str());
        return true;
    }

    void SetDetectedCallback(DetectedCallback cb) override {
        detected_cb_ = std::move(cb);
    }

    void Feed(const int16_t* data, size_t samples) override {
        if (!available_ || data == nullptr || samples == 0) {
            return;
        }
        if (float_buf_.size() < samples) {
            float_buf_.resize(samples);
        }
        for (size_t i = 0; i < samples; i++) {
            float_buf_[i] = static_cast<float>(data[i]) / 32768.0f;
        }
        spotter_.AcceptWaveform(float_buf_.data(),
                                static_cast<int32_t>(samples));

        // Decode every whole chunk that is now available. The spotter re-arms
        // itself after ~1.5 s of trailing silence, so no explicit Reset() on
        // detection is needed (same behavior as the sherpa backend).
        results_.clear();
        spotter_.DecodeAvailable(&results_);
        for (const auto& r : results_) {
            if (!r.keyword.empty() && detected_cb_) {
                detected_cb_(r.keyword);
            }
        }
    }

    void Reset() override { spotter_.Reset(); }

    bool Available() const override { return available_; }

private:
    kws::KeywordSpotter spotter_;
    std::vector<float> float_buf_;
    std::vector<kws::KeywordResult> results_;
    DetectedCallback detected_cb_;
    bool available_ = false;
};

}  // namespace

std::unique_ptr<WakeWordEngine> WakeWordEngine::Create() {
    return std::make_unique<MnnWakeWord>();
}

}  // namespace xzcli