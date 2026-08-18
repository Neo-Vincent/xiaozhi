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
    std::string prompt_dir;      // directory with device-side wake prompt WAVs
                                 // (16k mono; "wake.wav" = "在的", played on an
                                 // idle/music wake before the session starts;
                                 // "network.wav" = "网络未连接", played as
                                 // feedback when waking while disconnected).
                                 // Empty = prompts disabled (wake starts the
                                 // session directly, as before).
    int protocol_version = 1;    // 1, 2, or 3
    int sample_rate = 16000;
    int playback_rate = 0;       // playback sample rate; 0 = use sample_rate.
                                 // R1 (OpenSL ES) uses 44100 for native MP3.
    int frame_duration_ms = 60;
    bool use_aec = false;      // off by default: local AEC3 can over-suppress the
                               // near-end speech on some devices; enable explicitly.
                               // REQUIRED for efficient music-wake: with AEC on, the
                               // music echo is cancelled from the mic (music PCM is
                               // fed as the AEC render reference) and the wake-word
                               // KWS stays VAD-gated (low CPU). With AEC off the KWS
                               // is fed continuously during music so the wake word
                               // still works, at higher CPU cost.
    bool use_ns = false;       // WebRTC noise suppression ONLY (no AEC3): cleans a
                               // low-SNR far-field mic before upload. Same APM as
                               // use_aec but echo canceller disabled, so no render
                               // reference is fed. Helps quiet/short consonants
                               // survive the server ASR.
    bool use_audio = true;     // set false for headless protocol testing
    int mic_gain_db = 10;      // extra fixed digital gain (dB) for a quiet mic,
                               // applied on the RAW capture BEFORE AEC/VAD/encode
                               // (0 = none)
    int aec_render_delay_ms = 670;  // echo-path delay: how far ahead of the mic
                               // capture the AEC render reference is fed. The
                               // OpenSL playback pipeline buffers audio (pending
                               // + OpenSL queue + HAL), so the reference must be
                               // delayed by roughly that latency to align with
                               // the echo in the capture. Tuned for the R1.
    std::string dump_wav_path; // debug: write the (echo-cancelled) mic PCM to a
                               // 16k mono 16-bit WAV for sampling-quality checks
    std::string dump_raw_wav_path; // debug: write the RAW (pre-AEC) mic PCM to a
                                   // 16k mono 16-bit WAV (compare vs post-AEC)
    std::string input_device;  // capture device name (ignored by OpenSL ES)
    std::string output_device; // playback device name (ignored by OpenSL ES)
    int http_port = 0;         // 0 = HTTP config server disabled
    std::string config_path;   // JSON config file for HTTP server persistence
    bool use_keyboard = true;  // false when embedded (Android app, no console)
    int log_level = 2;         // 0=error 1=warn 2=info 3=debug (default info;
                               // debug emits per-frame logs, keep off on the R1)

    // AP provisioning mode (open hotspot). When the engine can't reach the
    // server and the system has no saved WiFi network, it turns the radio into
    // an open access point (ap_ssid) so the phone can open the local HTTP
    // config page, enter the target SSID/password and switch to STA mode.
    bool ap_provision = true;  // enable the open-hotspot provisioning mode
    int ap_provision_timeout = 600;  // s: keep the hotspot up before backing off
    std::string ap_ssid = "XiaozhiR1";  // open hotspot SSID (no password)
    // Target network entered from the config page (persisted so the engine can
    // re-apply it / show it on the page; the system store holds the real copy).
    std::string wifi_ssid;
    std::string wifi_password;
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
