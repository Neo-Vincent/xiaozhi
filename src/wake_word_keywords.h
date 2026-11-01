#ifndef XIAOZHI_CLI_WAKE_WORD_KEYWORDS_H
#define XIAOZHI_CLI_WAKE_WORD_KEYWORDS_H

// Chinese (or plain-text) wake word -> pinyin token format used by the
// zipformer KWS models: space-separated pinyin phones plus "@display".
//
// Shared by the sherpa-onnx and MNN wake-word backends (both models are
// pinyin-tokenized). If the word already contains '@' it is passed through
// unchanged. Only characters in the table are supported; unknown characters are
// skipped (the table covers pinyin tokens present in the models' tokens.txt).
#include <string>
#include <vector>

namespace xzcli {

// Wake words with full pinyin coverage in kMap below. The app's default wake
// word lives in the config file (config.json.example / the APK template), not
// here.
inline constexpr const char* kSupportedWakeWords[] = {
    "天猫精灵", "小爱同学", "你好小智",
};

// Config `wake_word` may hold several wake words separated by ASCII/Chinese
// commas or "、"; "天猫精灵,小爱同学" loads both. Empty entries are ignored.
inline std::vector<std::string> ParseWakeWords(const std::string& value) {
    std::vector<std::string> words;
    std::string current;
    auto flush = [&]() {
        size_t begin = current.find_first_not_of(" \t\r\n");
        size_t end = current.find_last_not_of(" \t\r\n");
        if (begin != std::string::npos) {
            words.push_back(current.substr(begin, end - begin + 1));
        }
        current.clear();
    };
    for (size_t i = 0; i < value.size(); i++) {
        const char c = value[i];
        // UTF-8 full-width comma (，, E F BC 8C) and ideographic comma (、,
        // E3 80 81) are 3-byte sequences; split on their lead byte + tail.
        if (c == ',' || c == ';') {
            flush();
        } else if (static_cast<unsigned char>(c) == 0xEF && i + 2 < value.size() &&
                   static_cast<unsigned char>(value[i + 1]) == 0xBC &&
                   static_cast<unsigned char>(value[i + 2]) == 0x8C) {
            flush();
            i += 2;
        } else if (static_cast<unsigned char>(c) == 0xE3 && i + 2 < value.size() &&
                   static_cast<unsigned char>(value[i + 1]) == 0x80 &&
                   static_cast<unsigned char>(value[i + 2]) == 0x81) {
            flush();
            i += 2;
        } else {
            current += c;
        }
    }
    flush();
    return words;
}

// Map each known Chinese character to its model tokens; unknown characters are
// skipped. Returns an empty string when nothing maps.
inline std::string WakeWordTokens(const std::string& word) {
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
    return tokens;
}

inline std::string ConvertWakeWordToPinyin(const std::string& word) {
    if (word.find('@') != std::string::npos) {
        return word + "\n";
    }
    std::string tokens = WakeWordTokens(word);
    if (tokens.empty()) {
        // Unknown text: fall back to a built-in word rather than loading an
        // arbitrary keyword. The app default itself comes from the config.
        tokens = WakeWordTokens("你好小智");
    }
    return tokens + " @" + word + "\n";
}

}  // namespace xzcli

#endif  // XIAOZHI_CLI_WAKE_WORD_KEYWORDS_H
