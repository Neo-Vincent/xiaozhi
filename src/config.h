#ifndef XIAOZHI_CLI_CONFIG_H
#define XIAOZHI_CLI_CONFIG_H

#include <string>

namespace xzcli {

struct Config {
    std::string server_url = "wss://api.xiaozhi.me/";
    std::string token;
    std::string device_id;       // MAC-style unique device id
    std::string client_id;       // persistent client UUID
    std::string wake_word_model; // KWS model dir (CLI -m only; APK uses its
                                 // packaged copy, not configurable)
    std::string wake_word;       // e.g. "你好小智"
    std::string vad_model;       // silero_vad.onnx (CLI --vad-model only;
                                 // APK uses its packaged path, not configurable)
    int protocol_version = 1;    // 1, 2, or 3
    int sample_rate = 16000;
    int playback_rate = 0;       // playback sample rate; 0 = use sample_rate.
                                 // R1 (OpenSL ES) uses 44100 for native MP3.
    int frame_duration_ms = 60;
    bool use_aec = true;
    bool use_audio = true;     // set false for headless protocol testing
    std::string input_device;  // capture device name (ignored by OpenSL ES)
    std::string output_device; // playback device name (ignored by OpenSL ES)
    int http_port = 0;         // 0 = HTTP config server disabled
    std::string config_path;   // JSON config file for HTTP server persistence
    bool use_keyboard = true;  // false when embedded (Android app, no console)
    int log_level = 2;         // 0=error 1=warn 2=info 3=debug (default info;
                               // debug emits per-frame logs, keep off on the R1)
};

// Loads config from a JSON config file into cfg. Returns true if a file was
// found and parsed.
bool LoadConfigFile(const std::string& path, Config& cfg);
// Saves cfg to a JSON config file. Returns true on success.
bool SaveConfigFile(const std::string& path, const Config& cfg);

// Loads config from CLI args (priority) and a JSON config file (fallback).
bool LoadConfig(int argc, char** argv, Config& cfg);
void PrintUsage(const char* prog);

}  // namespace xzcli

#endif  // XIAOZHI_CLI_CONFIG_H
