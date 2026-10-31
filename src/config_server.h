#ifndef XIAOZHI_CLI_CONFIG_SERVER_H
#define XIAOZHI_CLI_CONFIG_SERVER_H

#include <array>
#include <functional>
#include <mutex>
#include <string>

#include "config.h"
#include "http_server.h"
#include "log_store.h"
#include "system_info.h"

namespace xzcli {

// Parsed LED control request from POST /api/led (each field optional). The
// application maps this onto its ILedController.
struct LedControl {
    bool has_enabled = false;
    bool enabled = true;
    bool has_mode = false;
    bool mode_auto = true;  // false = manual
    bool has_color = false;
    uint32_t color = 0;  // 0xRRGGBB
    bool has_brightness = false;
    int brightness = 50;  // 0-100
};

// Web UI + JSON API to configure the xiaozhi server on-device.
//
// Endpoints:
//   GET  /              -> HTML form (config editor)
//   GET  /config        -> current config as JSON
//   POST /config        -> save form fields to config file + memory
//   GET  /status        -> connection status + system info (CPU, memory, music)
//   GET  /chat          -> HTML chat UI
//   GET  /log           -> HTML log viewer (only when XZ_ENABLE_LOG_PAGE)
//   POST /api/chat      -> send a text message to the server
//   GET  /api/chat      -> chat history as JSON
//   GET  /api/status    -> status as JSON
class ConfigServer {
public:
    ConfigServer(const std::string& config_path, Config& cfg);

    // Shares the App's config_mutex_ so the HTTP thread's writes to cfg_ are
    // serialized with the engine's cross-thread reads. Must be set before the
    // HTTP server starts serving requests.
    void SetConfigMutex(std::mutex* m) { cfg_mutex_ = m; }

    void Attach(HttpServer& server);

    // Callback invoked after a successful POST /config save. Lets the
    // application re-read config or reconnect.
    void OnConfigSaved(std::function<void(const Config&)> cb);

    // Provides runtime status to render in /status: connection state and
    // session id. Invoked for each /status request.
    void SetStatusProvider(std::function<void(std::string& conn_state,
                                              std::string& session_id,
                                              std::string& detail)> cb);

    // Send a text message to the server (returns false if not connected).
    void SetChatSender(std::function<bool(const std::string&)> cb);

    // Fetch chat history. Each entry is {role, text, emotion}.
    void SetChatHistoryProvider(
        std::function<std::vector<std::array<std::string, 3>>()> cb);

    // Fetch music playback state as a short display string: the server-supplied
    // "title - artist", or just "播放中"/"已暂停" when there is no metadata.
    void SetMusicStatusProvider(std::function<std::string()> cb);

    // Provides local VAD + mic level + wake status for /status: vad_speaking
    // (mic input detected as speech), mic_level (0-100), wake_count (total wake
    // events), wake_ago_s (seconds since the last wake, -1 if never) and
    // kws_ready (wake-word engine initialized).
    void SetInputStatusProvider(
        std::function<void(bool& vad_speaking, int& mic_level, int& wake_count,
                           int& wake_ago_s, bool& kws_ready)> cb);

    // Continuous-conversation runtime state for /status: whether the local
    // VAD gate is currently forwarding real audio, and how many milliseconds
    // remain in the follow-up window (0 = none).
    void SetConversationStatusProvider(
        std::function<void(bool& uplink_gate_open, int& followup_remaining_ms)> cb) {
        conversation_status_provider_ = std::move(cb);
    }

    // Describes the active mic capture path for /status. `info` is a short
    // human-readable string (e.g. "4mic · 波束成形 · helper 已连接 · AEC 关"),
    // `is_4mic` tells whether capture currently goes through the R1 4-mic
    // front-end (switches the row label to "Mic 电平（uni4mic）").
    void SetCaptureStatusProvider(
        std::function<void(std::string& info, bool& is_4mic)> cb) {
        capture_status_provider_ = std::move(cb);
    }

    // Provides a JSON object describing recent physical key events (reported
    // from the foreground activity via the framework KeyEvent path). Returned
    // as the "keys" field of /api/status and rendered by the /status page.
    void SetKeyMonitorProvider(std::function<std::string()> cb) {
        key_monitor_provider_ = std::move(cb);
    }

    // Get/set the playback volume (0-100). The application wires these to its
    // audio backend so the web UI slider actually changes the output level.
    void SetVolumeGetter(std::function<int()> cb) { volume_getter_ = std::move(cb); }
    void SetVolumeSetter(std::function<void(int)> cb) { volume_setter_ = std::move(cb); }

    // Start/trigger an AEC echo-path calibration asynchronously. cb is invoked
    // from POST /api/aec/calibrate, sets *error on failure to start, and MUST
    // return without blocking (the calibration itself runs on the app's own
    // worker thread; progress/completion is read via SetAecCalibStatusProvider).
    void SetAecCalibStartCallback(std::function<void(std::string* error)> cb) {
        aec_calib_start_ = std::move(cb);
    }

    // Runtime AEC calibration status for /api/status: cb fills whether a
    // calibration is in progress, the last measured delay (>= 0) or -1, and a
    // human-readable error string.
    void SetAecCalibStatusProvider(std::function<void(bool&, int&, std::string&)> cb) {
        aec_calib_status_ = std::move(cb);
    }

    // POST /api/aec/test: play a known broadband signal through the normal
    // playback + AEC render path for N seconds (blocks the request). Used with
    // dump_wav_path/dump_raw_wav_path to measure ERLE on the real device.
    void SetAecSelfTestCallback(std::function<void(int, bool)> cb) {
        aec_self_test_ = std::move(cb);
    }

    // POST /api/aec/delay: set aec_render_delay_ms at runtime (0..2000) and
    // persist it. Returns the applied value. Used to sweep the echo-path delay
    // against POST /api/aec/test when tuning the 4-mic path.
    void SetAecDelaySetter(std::function<int(int)> cb) {
        aec_delay_setter_ = std::move(cb);
    }

    // LED status for /api/led (JSON string, produced by the application from
    // its ILedController) and control requests (master switch / auto / manual
    // color + brightness) from the web UI.
    void SetLedStatusProvider(std::function<std::string()> cb) {
        led_status_provider_ = std::move(cb);
    }
    void SetLedControlCallback(std::function<void(const LedControl&)> cb) {
        led_control_cb_ = std::move(cb);
    }

#if XZ_ENABLE_LOG_PAGE
    // Rolling log store fed by the application (state transitions + protocol
    // traffic); rendered by GET /log and drained by GET /api/log. Owned by the
    // caller (the App) and kept alive for the whole session.
    void SetLogStore(LogStore* store) { log_store_ = store; }
#endif

    // WiFi (AP provisioning): status JSON, async connect trigger, and manual
    // AP on/off. Wired by the application to its IWifi controller.
    void SetWifiStatusProvider(std::function<std::string()> cb) {
        wifi_status_provider_ = std::move(cb);
    }
    void SetWifiScanProvider(std::function<std::string(int)> cb) {
        wifi_scan_provider_ = std::move(cb);
    }
    void SetWifiConnectCallback(std::function<std::string(const std::string&,
                                                          const std::string&,
                                                          bool)> cb) {
        wifi_connect_cb_ = std::move(cb);
    }
    void SetWifiApCallback(std::function<bool(bool enable)> cb) {
        wifi_ap_cb_ = std::move(cb);
    }

private:
    void HandleIndex(const HttpRequest& req, HttpResponse& res);
    void HandleGetConfig(const HttpRequest& req, HttpResponse& res);
    void HandlePostConfig(const HttpRequest& req, HttpResponse& res);
    void HandleStatus(const HttpRequest& req, HttpResponse& res);
    void HandleChat(const HttpRequest& req, HttpResponse& res);
    void HandlePostChat(const HttpRequest& req, HttpResponse& res);
    void HandleGetChatHistory(const HttpRequest& req, HttpResponse& res);
    void HandleGetVolume(const HttpRequest& req, HttpResponse& res);
    void HandlePostVolume(const HttpRequest& req, HttpResponse& res);
    void HandlePostAecCalib(const HttpRequest& req, HttpResponse& res);
    void HandlePostAecTest(const HttpRequest& req, HttpResponse& res);
    void HandlePostAecDelay(const HttpRequest& req, HttpResponse& res);
    void HandleGetLed(const HttpRequest& req, HttpResponse& res);
    void HandlePostLed(const HttpRequest& req, HttpResponse& res);
    void HandleWifiStatus(const HttpRequest& req, HttpResponse& res);
    void HandlePostWifiConnect(const HttpRequest& req, HttpResponse& res);
    void HandlePostWifiAp(const HttpRequest& req, HttpResponse& res);
#if XZ_ENABLE_LOG_PAGE
    void HandleLog(const HttpRequest& req, HttpResponse& res);
    void HandleApiLog(const HttpRequest& req, HttpResponse& res);
    void HandleClearLog(const HttpRequest& req, HttpResponse& res);
#endif
    int CurrentVolume() const;

    std::string config_path_;
    Config& cfg_;
    std::mutex* cfg_mutex_ = nullptr;  // borrowed from the App; may be null
    SystemMonitor system_monitor_;
    std::function<void(const Config&)> on_config_saved_;
    std::function<void(std::string&, std::string&, std::string&)> status_provider_;
    std::function<bool(const std::string&)> chat_sender_;
    std::function<std::vector<std::array<std::string, 3>>()> chat_history_provider_;
    std::function<std::string()> music_status_provider_;
    std::function<void(bool&, int&, int&, int&, bool&)> input_status_provider_;
    std::function<void(bool&, int&)> conversation_status_provider_;
    std::function<void(std::string&, bool&)> capture_status_provider_;
    std::function<std::string()> key_monitor_provider_;
    std::function<int()> volume_getter_;
    std::function<void(int)> volume_setter_;
    std::function<void(std::string* error)> aec_calib_start_;
    std::function<void(bool&, int&, std::string&)> aec_calib_status_;
    std::function<void(int, bool)> aec_self_test_;
    std::function<int(int)> aec_delay_setter_;
    std::function<std::string()> led_status_provider_;
    std::function<void(const LedControl&)> led_control_cb_;
    std::function<std::string()> wifi_status_provider_;
    std::function<std::string(int)> wifi_scan_provider_;
    std::function<std::string(const std::string&, const std::string&, bool)>
        wifi_connect_cb_;
    std::function<bool(bool enable)> wifi_ap_cb_;
#if XZ_ENABLE_LOG_PAGE
    LogStore* log_store_ = nullptr;
#endif
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_CONFIG_SERVER_H
