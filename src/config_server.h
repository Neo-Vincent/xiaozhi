#ifndef XIAOZHI_CLI_CONFIG_SERVER_H
#define XIAOZHI_CLI_CONFIG_SERVER_H

#include <functional>
#include <string>

#include "config.h"
#include "http_server.h"
#include "system_info.h"

namespace xzcli {

// Web UI + JSON API to configure the xiaozhi server on-device.
//
// Endpoints:
//   GET  /              -> HTML form (config editor)
//   GET  /config        -> current config as JSON
//   POST /config        -> save form fields to config file + memory
//   GET  /status        -> connection status + system info (CPU, memory, music)
//   GET  /chat          -> HTML chat UI
//   POST /api/chat      -> send a text message to the server
//   GET  /api/chat      -> chat history as JSON
//   GET  /api/status    -> status as JSON
class ConfigServer {
public:
    ConfigServer(const std::string& config_path, Config& cfg);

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

    // Fetch chat history. Each entry is {role, text}.
    void SetChatHistoryProvider(
        std::function<std::vector<std::pair<std::string, std::string>>()> cb);

    // Fetch music playback state as a short string (e.g. "playing - song.mp3 (70%)").
    void SetMusicStatusProvider(std::function<std::string()> cb);

private:
    void HandleIndex(const HttpRequest& req, HttpResponse& res);
    void HandleGetConfig(const HttpRequest& req, HttpResponse& res);
    void HandlePostConfig(const HttpRequest& req, HttpResponse& res);
    void HandleStatus(const HttpRequest& req, HttpResponse& res);
    void HandleChat(const HttpRequest& req, HttpResponse& res);
    void HandlePostChat(const HttpRequest& req, HttpResponse& res);
    void HandleGetChatHistory(const HttpRequest& req, HttpResponse& res);

    std::string config_path_;
    Config& cfg_;
    SystemMonitor system_monitor_;
    std::function<void(const Config&)> on_config_saved_;
    std::function<void(std::string&, std::string&, std::string&)> status_provider_;
    std::function<bool(const std::string&)> chat_sender_;
    std::function<std::vector<std::pair<std::string, std::string>>()> chat_history_provider_;
    std::function<std::string()> music_status_provider_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_CONFIG_SERVER_H
