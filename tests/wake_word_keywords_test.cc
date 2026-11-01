// Wake-word keyword presets: pinyin conversion and multi-word parsing.
#include <cstdio>
#include <fstream>
#include <set>
#include <string>
#include <vector>

#include "wake_word_keywords.h"

namespace {

int g_failures = 0;

void Expect(bool ok, const std::string& what) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what.c_str());
        g_failures++;
    }
}

void ExpectTokens(const std::string& word, const std::string& expected) {
    const std::string got = xzcli::WakeWordTokens(word);
    Expect(got == expected,
           word + ": expected pinyin '" + expected + "', got '" + got + "'");
}

void ExpectList(const std::string& input, const std::vector<std::string>& expected) {
    const std::vector<std::string> got = xzcli::ParseWakeWords(input);
    bool ok = got.size() == expected.size();
    for (size_t i = 0; ok && i < got.size(); i++) {
        ok = got[i] == expected[i];
    }
    if (!ok) {
        std::string msg = "ParseWakeWords('" + input + "') ->";
        for (const auto& w : got) msg += " [" + w + "]";
        Expect(false, msg);
    }
}

// Every pinyin token produced for a preset must exist in the KWS model's
// tokens.txt, otherwise the keyword is silently unusable on-device.
void CheckTokensExist(const std::string& tokens_path) {
    std::ifstream in(tokens_path);
    if (!in) {
        printf("skip token check (no %s)\n", tokens_path.c_str());
        return;
    }
    std::set<std::string> model_tokens;
    std::string line;
    while (std::getline(in, line)) {
        const size_t space = line.rfind(' ');
        model_tokens.insert(space == std::string::npos ? line : line.substr(0, space));
    }
    for (const char* word : xzcli::kSupportedWakeWords) {
        const std::string pinyin = xzcli::WakeWordTokens(word);
        size_t start = 0;
        while (start < pinyin.size()) {
            size_t end = pinyin.find(' ', start);
            if (end == std::string::npos) end = pinyin.size();
            if (end > start) {
                const std::string token = pinyin.substr(start, end - start);
                Expect(model_tokens.count(token) != 0,
                       std::string(word) + ": token '" + token +
                           "' missing from tokens.txt");
            }
            start = end + 1;
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    // The pinyin the KWS model expects for the built-in wake words.
    ExpectTokens("天猫精灵", "t iān m āo j īng l íng");
    ExpectTokens("小爱同学", "x iǎo à i t óng x ué");
    ExpectTokens("你好小智", "n ǐ h ǎo x iǎo zh ì");

    // Display phrase is preserved for the detected-keyword callback.
    Expect(xzcli::ConvertWakeWordToPinyin("天猫精灵") ==
               "t iān m āo j īng l íng @天猫精灵\n",
           "ConvertWakeWordToPinyin keeps the display phrase");

    // Unknown characters fall back to a built-in word's pinyin (the app default
    // itself comes from the config file).
    Expect(xzcli::WakeWordTokens("未知词").empty(),
           "unmapped word has no pinyin tokens");
    Expect(xzcli::ConvertWakeWordToPinyin("未知词") ==
               xzcli::WakeWordTokens("你好小智") + " @未知词\n",
           "unknown word falls back to a built-in wake word");

    ExpectList("天猫精灵", {"天猫精灵"});
    ExpectList("天猫精灵,小爱同学", {"天猫精灵", "小爱同学"});
    ExpectList(" 天猫精灵 ， 小爱同学、你好小智 ", {"天猫精灵", "小爱同学", "你好小智"});
    ExpectList("天猫精灵;小爱同学", {"天猫精灵", "小爱同学"});
    ExpectList("", {});
    ExpectList(" , 、 ", {});

    if (argc > 1) {
        CheckTokensExist(argv[1]);
    }

    if (g_failures != 0) {
        fprintf(stderr, "RESULT: FAIL (%d)\n", g_failures);
        return 1;
    }
    printf("RESULT: PASS\n");
    return 0;
}
