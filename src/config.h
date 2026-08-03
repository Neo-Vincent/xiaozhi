#ifndef XIAOZHI_CLI_CONFIG_H
#define XIAOZHI_CLI_CONFIG_H

#include <string>

namespace xzcli {

struct Config {
    std::string server_url = "wss://api.xiaozhi.me/";
    std::string token;
    std::string device_id;       // MAC-style unique device id
    std::string client_id;       // persistent client UUID
    std::string wake_word_model; // path to sherpa-onnx KWS model dir
    std::string wake_word;       // e.g. "你好小智"
    int protocol_version = 1;    // 1, 2, or 3
    int sample_rate = 16000;
    int frame_duration_ms = 60;
    bool use_aec = true;
    bool use_audio = true;     // set false for headless protocol testing
    int input_device = -1;     // -1 = default
    int output_device = -1;
};

// Loads config from CLI args (priority) and a JSON config file (fallback).
bool LoadConfig(int argc, char** argv, Config& cfg);
void PrintUsage(const char* prog);

}  // namespace xzcli

#endif  // XIAOZHI_CLI_CONFIG_H
