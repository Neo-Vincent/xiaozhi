#include "config.h"

#include <cstdio>
#include <cstring>
#include <cstdlib>

#include "cJSON.h"

namespace xzcli {

static std::string ReadFile(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (f == nullptr) {
        return "";
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string buf;
    buf.resize(static_cast<size_t>(size));
    size_t got = fread(&buf[0], 1, buf.size(), f);
    buf.resize(got);
    fclose(f);
    return buf;
}

bool LoadConfigFile(const std::string& path, Config& cfg) {
    std::string text = ReadFile(path);
    if (text.empty()) {
        return false;
    }
    cJSON* root = cJSON_Parse(text.c_str());
    if (root == nullptr) {
        return false;
    }
    auto get_str = [&](const char* key) -> const char* {
        const cJSON* v = cJSON_GetObjectItem(root, key);
        return (v != nullptr && cJSON_IsString(v)) ? v->valuestring : nullptr;
    };
    const cJSON* v = cJSON_GetObjectItem(root, "server_url");
    if (cJSON_IsString(v)) cfg.server_url = v->valuestring;
    v = cJSON_GetObjectItem(root, "token");
    if (cJSON_IsString(v)) cfg.token = v->valuestring;
    v = cJSON_GetObjectItem(root, "device_id");
    if (cJSON_IsString(v)) cfg.device_id = v->valuestring;
    v = cJSON_GetObjectItem(root, "client_id");
    if (cJSON_IsString(v)) cfg.client_id = v->valuestring;
    v = cJSON_GetObjectItem(root, "wake_word");
    if (cJSON_IsString(v)) cfg.wake_word = v->valuestring;
    v = cJSON_GetObjectItem(root, "prompt_dir");
    if (cJSON_IsString(v)) cfg.prompt_dir = v->valuestring;
    v = cJSON_GetObjectItem(root, "wake_prompt_mode");
    if (cJSON_IsString(v)) cfg.wake_prompt_mode = v->valuestring;
    v = cJSON_GetObjectItem(root, "wake_prompt_guard_ms");
    if (cJSON_IsNumber(v)) cfg.wake_prompt_guard_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "wake_prompt_defer_ms");
    if (cJSON_IsNumber(v)) cfg.wake_prompt_defer_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "protocol_version");
    if (cJSON_IsNumber(v)) cfg.protocol_version = v->valueint;
    v = cJSON_GetObjectItem(root, "sample_rate");
    if (cJSON_IsNumber(v)) cfg.sample_rate = v->valueint;
    v = cJSON_GetObjectItem(root, "playback_rate");
    if (cJSON_IsNumber(v)) cfg.playback_rate = v->valueint;
    v = cJSON_GetObjectItem(root, "max_volume");
    if (cJSON_IsNumber(v)) {
        cfg.max_volume = v->valueint;
        if (cfg.max_volume < 0) cfg.max_volume = 0;
        if (cfg.max_volume > 100) cfg.max_volume = 100;
    }
    v = cJSON_GetObjectItem(root, "frame_duration_ms");
    if (cJSON_IsNumber(v)) cfg.frame_duration_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "use_aec");
    if (cJSON_IsBool(v)) cfg.use_aec = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "use_ns");
    if (cJSON_IsBool(v)) cfg.use_ns = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "helper_aec");
    if (cJSON_IsBool(v)) cfg.helper_aec = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "use_audio");
    if (cJSON_IsBool(v)) cfg.use_audio = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "vad_trigger");
    if (cJSON_IsBool(v)) cfg.vad_trigger = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "kws_always_feed");
    if (cJSON_IsBool(v)) cfg.kws_always_feed = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "full_duplex");
    if (cJSON_IsBool(v)) cfg.full_duplex = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "barge_in");
    if (cJSON_IsBool(v)) cfg.barge_in = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "session_idle_timeout_s");
    if (cJSON_IsNumber(v)) cfg.session_idle_timeout_s = v->valueint;
    v = cJSON_GetObjectItem(root, "continuous_mode");
    if (cJSON_IsString(v) && (std::strcmp(v->valuestring, "followup") == 0 ||
                              std::strcmp(v->valuestring, "always") == 0)) {
        cfg.continuous_mode = v->valuestring;
    }
    v = cJSON_GetObjectItem(root, "first_turn_window_ms");
    if (cJSON_IsNumber(v)) cfg.first_turn_window_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "followup_window_ms");
    if (cJSON_IsNumber(v)) cfg.followup_window_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "uplink_vad_gate");
    if (cJSON_IsBool(v)) cfg.uplink_vad_gate = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "uplink_open_ms");
    if (cJSON_IsNumber(v)) cfg.uplink_open_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "uplink_preroll_ms");
    if (cJSON_IsNumber(v)) cfg.uplink_preroll_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "uplink_max_turn_ms");
    if (cJSON_IsNumber(v)) cfg.uplink_max_turn_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "use_keyboard");
    if (cJSON_IsBool(v)) cfg.use_keyboard = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "mic_gain");
    if (cJSON_IsNumber(v)) cfg.mic_gain_db = v->valueint;
    v = cJSON_GetObjectItem(root, "vad_pre_gate_db");
    if (cJSON_IsNumber(v)) cfg.vad_pre_gate_db = v->valuedouble;
    v = cJSON_GetObjectItem(root, "vad_threshold");
    if (cJSON_IsNumber(v)) cfg.vad_threshold = static_cast<float>(v->valuedouble);
    v = cJSON_GetObjectItem(root, "kws_preroll_frames");
    if (cJSON_IsNumber(v)) cfg.kws_preroll_frames = v->valueint;
    v = cJSON_GetObjectItem(root, "aec_render_delay_ms");
    if (cJSON_IsNumber(v)) cfg.aec_render_delay_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "tx_resume_guard_ms");
    if (cJSON_IsNumber(v)) cfg.tx_resume_guard_ms = v->valueint;
    v = cJSON_GetObjectItem(root, "dump_wav_path");
    if (cJSON_IsString(v)) cfg.dump_wav_path = v->valuestring;
    v = cJSON_GetObjectItem(root, "dump_raw_wav_path");
    if (cJSON_IsString(v)) cfg.dump_raw_wav_path = v->valuestring;
    v = cJSON_GetObjectItem(root, "input_device");
    if (cJSON_IsString(v)) cfg.input_device = v->valuestring;
    v = cJSON_GetObjectItem(root, "output_device");
    if (cJSON_IsString(v)) cfg.output_device = v->valuestring;
    v = cJSON_GetObjectItem(root, "capture_backend");
    if (cJSON_IsString(v)) cfg.capture_backend = v->valuestring;
    v = cJSON_GetObjectItem(root, "log_level");
    if (cJSON_IsNumber(v)) cfg.log_level = v->valueint;
    v = cJSON_GetObjectItem(root, "ap_provision");
    if (cJSON_IsBool(v)) cfg.ap_provision = cJSON_IsTrue(v);
    v = cJSON_GetObjectItem(root, "ap_provision_timeout");
    if (cJSON_IsNumber(v)) cfg.ap_provision_timeout = v->valueint;
    v = cJSON_GetObjectItem(root, "ap_ssid");
    if (cJSON_IsString(v)) cfg.ap_ssid = v->valuestring;
    v = cJSON_GetObjectItem(root, "wifi_ssid");
    if (cJSON_IsString(v)) cfg.wifi_ssid = v->valuestring;
    v = cJSON_GetObjectItem(root, "wifi_password");
    if (cJSON_IsString(v)) cfg.wifi_password = v->valuestring;
    v = cJSON_GetObjectItem(root, "timers");
    if (cJSON_IsArray(v)) {
        const cJSON* item = nullptr;
        cJSON_ArrayForEach(item, v) {
            if (!cJSON_IsObject(item)) continue;
            PersistedTimer t;
            const cJSON* d = cJSON_GetObjectItem(item, "daily");
            if (cJSON_IsBool(d)) t.daily = cJSON_IsTrue(d);
            const cJSON* f = cJSON_GetObjectItem(item, "fire_at_ms");
            if (cJSON_IsNumber(f)) t.fire_at_ms = static_cast<long long>(f->valuedouble);
            const cJSON* l = cJSON_GetObjectItem(item, "label");
            if (cJSON_IsString(l)) t.label = l->valuestring;
            cfg.timers.push_back(t);
        }
    }
    cJSON_Delete(root);
    return true;
}

bool SaveConfigFile(const std::string& path, const Config& cfg) {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "server_url", cfg.server_url.c_str());
    cJSON_AddStringToObject(root, "token", cfg.token.c_str());
    cJSON_AddStringToObject(root, "device_id", cfg.device_id.c_str());
    cJSON_AddStringToObject(root, "client_id", cfg.client_id.c_str());
    cJSON_AddStringToObject(root, "wake_word", cfg.wake_word.c_str());
    cJSON_AddStringToObject(root, "prompt_dir", cfg.prompt_dir.c_str());
    cJSON_AddStringToObject(root, "wake_prompt_mode", cfg.wake_prompt_mode.c_str());
    cJSON_AddNumberToObject(root, "wake_prompt_guard_ms", cfg.wake_prompt_guard_ms);
    cJSON_AddNumberToObject(root, "wake_prompt_defer_ms", cfg.wake_prompt_defer_ms);
    cJSON_AddNumberToObject(root, "protocol_version", cfg.protocol_version);
    cJSON_AddNumberToObject(root, "sample_rate", cfg.sample_rate);
    cJSON_AddNumberToObject(root, "playback_rate", cfg.playback_rate);
    cJSON_AddNumberToObject(root, "max_volume", cfg.max_volume);
    cJSON_AddNumberToObject(root, "frame_duration_ms", cfg.frame_duration_ms);
    cJSON_AddBoolToObject(root, "use_aec", cfg.use_aec);
    cJSON_AddBoolToObject(root, "use_ns", cfg.use_ns);
    cJSON_AddBoolToObject(root, "helper_aec", cfg.helper_aec);
    cJSON_AddBoolToObject(root, "use_audio", cfg.use_audio);
    cJSON_AddBoolToObject(root, "vad_trigger", cfg.vad_trigger);
    cJSON_AddBoolToObject(root, "kws_always_feed", cfg.kws_always_feed);
    cJSON_AddBoolToObject(root, "full_duplex", cfg.full_duplex);
    cJSON_AddBoolToObject(root, "barge_in", cfg.barge_in);
    cJSON_AddNumberToObject(root, "session_idle_timeout_s", cfg.session_idle_timeout_s);
    cJSON_AddStringToObject(root, "continuous_mode", cfg.continuous_mode.c_str());
    cJSON_AddNumberToObject(root, "first_turn_window_ms", cfg.first_turn_window_ms);
    cJSON_AddNumberToObject(root, "followup_window_ms", cfg.followup_window_ms);
    cJSON_AddBoolToObject(root, "uplink_vad_gate", cfg.uplink_vad_gate);
    cJSON_AddNumberToObject(root, "uplink_open_ms", cfg.uplink_open_ms);
    cJSON_AddNumberToObject(root, "uplink_preroll_ms", cfg.uplink_preroll_ms);
    cJSON_AddNumberToObject(root, "uplink_max_turn_ms", cfg.uplink_max_turn_ms);
    cJSON_AddBoolToObject(root, "use_keyboard", cfg.use_keyboard);
    cJSON_AddNumberToObject(root, "mic_gain", cfg.mic_gain_db);
    cJSON_AddNumberToObject(root, "vad_pre_gate_db", cfg.vad_pre_gate_db);
    cJSON_AddNumberToObject(root, "vad_threshold", cfg.vad_threshold);
    cJSON_AddNumberToObject(root, "kws_preroll_frames", cfg.kws_preroll_frames);
    cJSON_AddNumberToObject(root, "aec_render_delay_ms", cfg.aec_render_delay_ms);
    cJSON_AddNumberToObject(root, "tx_resume_guard_ms", cfg.tx_resume_guard_ms);
    cJSON_AddStringToObject(root, "dump_wav_path", cfg.dump_wav_path.c_str());
    cJSON_AddStringToObject(root, "dump_raw_wav_path", cfg.dump_raw_wav_path.c_str());
    cJSON_AddStringToObject(root, "input_device", cfg.input_device.c_str());
    cJSON_AddStringToObject(root, "output_device", cfg.output_device.c_str());
    cJSON_AddStringToObject(root, "capture_backend", cfg.capture_backend.c_str());
    cJSON_AddNumberToObject(root, "log_level", cfg.log_level);
    cJSON_AddBoolToObject(root, "ap_provision", cfg.ap_provision);
    cJSON_AddNumberToObject(root, "ap_provision_timeout", cfg.ap_provision_timeout);
    cJSON_AddStringToObject(root, "ap_ssid", cfg.ap_ssid.c_str());
    cJSON_AddStringToObject(root, "wifi_ssid", cfg.wifi_ssid.c_str());
    cJSON_AddStringToObject(root, "wifi_password", cfg.wifi_password.c_str());
    cJSON* timers = cJSON_CreateArray();
    for (const auto& t : cfg.timers) {
        cJSON* item = cJSON_CreateObject();
        cJSON_AddBoolToObject(item, "daily", t.daily);
        cJSON_AddNumberToObject(item, "fire_at_ms", static_cast<double>(t.fire_at_ms));
        cJSON_AddStringToObject(item, "label", t.label.c_str());
        cJSON_AddItemToArray(timers, item);
    }
    cJSON_AddItemToObject(root, "timers", timers);
    char* str = cJSON_Print(root);
    bool ok = false;
    if (str != nullptr) {
        FILE* f = fopen(path.c_str(), "wb");
        if (f != nullptr) {
            fwrite(str, 1, std::strlen(str), f);
            fclose(f);
            ok = true;
        }
        cJSON_free(str);
    }
    cJSON_Delete(root);
    return ok;
}

void PrintUsage(const char* prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "Options:\n"
            "  -c, --config <file>      JSON config file\n"
            "  -u, --url <url>          xiaozhi server WebSocket URL (default wss://api.xiaozhi.me/)\n"
            "  -t, --token <token>      access token\n"
            "  -d, --device-id <id>     device id (default: MAC address)\n"
            "  -i, --client-id <id>     client uuid\n"
            "  -m, --wake-model <dir>   MNN KWS model directory (encoder/decoder/joiner)\n"
            "  -w, --wake-word <word>   wake word text; comma-separated for several\n"
            "                           (e.g. 天猫精灵,小爱同学; default from config)\n"
            "      --vad-model <file>   silero_vad.mnn neural VAD model (MNN)\n"
            "      --prompt-dir <dir>   dir with wake prompt WAVs (wake.wav /\n"
            "                           network.wav / alarm.wav, 16k mono; empty=off)\n"
            "  -p, --protocol <1|2|3>   binary protocol version (default 1)\n"
            "  -r, --rate <hz>          sample rate (default 16000)\n"
            "  -P, --playback-rate <hz> playback sample rate (R1: use 44100; 0=rate)\n"
            "  -f, --frame <ms>         frame duration (default 60)\n"
            "      --no-aec             disable echo cancellation\n"
            "      --use-ns             enable WebRTC noise suppression only (no AEC3)\n"
            "      --no-audio           run without audio devices (protocol test)\n"
            "      --vad-trigger        wake on local VAD speech onset (no KWS)\n"
            "      --mic-gain <db>      extra fixed digital mic gain (dB, 0=none)\n"
            "                           for a quiet capture device\n"
            "      --vad-pregate <db>    VAD energy pre-gate threshold (dBFS, default -50)\n"
            "      --vad-threshold <f>   Silero VAD speech threshold (default 0.25)\n"
            "      --kws-preroll <n>     wake-KWS pre-roll window length in frames\n"
            "                           (default 10 x 60 ms = 600ms)\n"
            "      --aec-delay <ms>     AEC echo-path render delay (ms); OpenSL\n"
            "                           playback buffers audio, tune to match\n"
            "      --tx-guard <ms>      after the speaker is cut (tts:stop), hold\n"
            "                           the mic uplink this many ms so the TTS tail\n"
            "                           is not sent as speech (default 400; 0=off)\n"
            "      --dump-wav <file>    write (echo-cancelled) mic PCM to a\n"
            "                           16k mono WAV for sampling diagnostics\n"
            "      --http-port <port>   start HTTP config server on port (0=off)\n"
            "      --config-file <path> JSON config file for HTTP persistence\n"
            "      --log-level <0-3>    logging verbosity: 0=error 1=warn 2=info\n"
            "                           3=debug (default 2; debug logs every frame)\n"
            "      --no-ap-provision     disable the AP open-hotspot provisioning\n"
            "                           mode (engine auto-starts it when there is\n"
            "                           no saved WiFi network and no server link)\n"
            "      --ap-ssid <ssid>      provisioning hotspot SSID (default XiaozhiR1)\n"
            "      --ap-timeout <sec>    keep the hotspot up (default 600)\n"
            "  -h, --help               show this help\n"
            "\n"
            "Keys (during a session):\n"
            "  SPACE  start/stop listening\n"
            "  q      quit\n",
            prog);
}

bool LoadConfig(int argc, char** argv, Config& cfg) {
    // Defaults for a Linux dev box: read MAC from /sys.
    if (cfg.device_id.empty()) {
        FILE* f = fopen("/sys/class/net/wlan0/address", "r");
        if (f == nullptr) {
            f = fopen("/sys/class/net/eth0/address", "r");
        }
        if (f != nullptr) {
            char mac[32] = {0};
            if (fgets(mac, sizeof(mac), f)) {
                cfg.device_id = mac;
            }
            fclose(f);
        }
    }
    if (cfg.device_id.empty()) {
        cfg.device_id = "00:00:00:00:00:00";
    }
    while (!cfg.device_id.empty() &&
           (cfg.device_id.back() == '\n' || cfg.device_id.back() == ' ')) {
        cfg.device_id.pop_back();
    }

    std::string config_file;
    for (int i = 1; i < argc; i++) {
        std::string arg = argv[i];
        auto next = [&](const char* name) -> const char* {
            if (i + 1 < argc) {
                return argv[++i];
            }
            fprintf(stderr, "missing value for %s\n", name);
            return nullptr;
        };
        if (arg == "-h" || arg == "--help") {
            PrintUsage(argv[0]);
            exit(0);
        } else if (arg == "-c" || arg == "--config") {
            config_file = next(arg.c_str());
            cfg.config_path = config_file;
        } else if (arg == "-u" || arg == "--url") {
            cfg.server_url = next(arg.c_str());
        } else if (arg == "-t" || arg == "--token") {
            cfg.token = next(arg.c_str());
        } else if (arg == "-d" || arg == "--device-id") {
            cfg.device_id = next(arg.c_str());
        } else if (arg == "-i" || arg == "--client-id") {
            cfg.client_id = next(arg.c_str());
        } else if (arg == "-m" || arg == "--wake-model") {
            cfg.wake_word_model = next(arg.c_str());
        } else if (arg == "-w" || arg == "--wake-word") {
            cfg.wake_word = next(arg.c_str());
        } else if (arg == "--vad-model") {
            cfg.vad_model = next(arg.c_str());
        } else if (arg == "--prompt-dir") {
            cfg.prompt_dir = next(arg.c_str());
        } else if (arg == "-p" || arg == "--protocol") {
            cfg.protocol_version = std::atoi(next(arg.c_str()));
        } else if (arg == "-r" || arg == "--rate") {
            cfg.sample_rate = std::atoi(next(arg.c_str()));
        } else if (arg == "-P" || arg == "--playback-rate") {
            cfg.playback_rate = std::atoi(next(arg.c_str()));
        } else if (arg == "-f" || arg == "--frame") {
            cfg.frame_duration_ms = std::atoi(next(arg.c_str()));
        } else if (arg == "--no-aec") {
            cfg.use_aec = false;
        } else if (arg == "--use-ns") {
            cfg.use_ns = true;
        } else if (arg == "--mic-gain") {
            cfg.mic_gain_db = std::atoi(next(arg.c_str()));
        } else if (arg == "--vad-pregate") {
            cfg.vad_pre_gate_db = std::atof(next(arg.c_str()));
        } else if (arg == "--vad-threshold") {
            cfg.vad_threshold = static_cast<float>(std::atof(next(arg.c_str())));
        } else if (arg == "--kws-preroll") {
            cfg.kws_preroll_frames = std::atoi(next(arg.c_str()));
        } else if (arg == "--aec-delay") {
            cfg.aec_render_delay_ms = std::atoi(next(arg.c_str()));
        } else if (arg == "--tx-guard") {
            cfg.tx_resume_guard_ms = std::atoi(next(arg.c_str()));
        } else if (arg == "--capture-backend") {
            cfg.capture_backend = next(arg.c_str());
        } else if (arg == "--no-audio") {
            cfg.use_audio = false;
        } else if (arg == "--vad-trigger") {
            cfg.vad_trigger = true;
        } else if (arg == "--no-vad-trigger") {
            cfg.vad_trigger = false;
        } else if (arg == "--dump-wav") {
            cfg.dump_wav_path = next(arg.c_str());
        } else if (arg == "--http-port") {
            cfg.http_port = std::atoi(next(arg.c_str()));
        } else if (arg == "--config-file") {
            cfg.config_path = next(arg.c_str());
        } else if (arg == "--log-level") {
            cfg.log_level = std::atoi(next(arg.c_str()));
        } else if (arg == "--no-ap-provision") {
            cfg.ap_provision = false;
        } else if (arg == "--ap-ssid") {
            cfg.ap_ssid = next(arg.c_str());
        } else if (arg == "--ap-timeout") {
            cfg.ap_provision_timeout = std::atoi(next(arg.c_str()));
        } else {
            fprintf(stderr, "unknown option: %s\n", arg.c_str());
            PrintUsage(argv[0]);
            return false;
        }
    }

    if (!config_file.empty()) {
        LoadConfigFile(config_file, cfg);
    } else if (!cfg.config_path.empty()) {
        LoadConfigFile(cfg.config_path, cfg);
    }
    return true;
}

}  // namespace xzcli
