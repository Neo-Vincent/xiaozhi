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

namespace xzcli {

inline std::string ConvertWakeWordToPinyin(const std::string& word) {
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

}  // namespace xzcli

#endif  // XIAOZHI_CLI_WAKE_WORD_KEYWORDS_H