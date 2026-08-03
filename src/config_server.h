#ifndef XIAOZHI_CLI_CONFIG_SERVER_H
#define XIAOZHI_CLI_CONFIG_SERVER_H

#include <string>

#include "config.h"
#include "http_server.h"

namespace xzcli {

// Web UI + JSON API to configure the xiaozhi server on-device.
//
// Endpoints:
//   GET  /              -> HTML form (config editor)
//   GET  /config        -> current config as JSON
//   POST /config        -> save form fields to config file + memory
//   GET  /status        -> connection status (connected / device info)
class ConfigServer {
public:
    ConfigServer(const std::string& config_path, Config& cfg);

    void Attach(HttpServer& server);

    // Callback invoked after a successful POST /config save. Lets the
    // application re-read config or reconnect.
    void OnConfigSaved(std::function<void(const Config&)> cb);

private:
    void HandleIndex(const HttpRequest& req, HttpResponse& res);
    void HandleGetConfig(const HttpRequest& req, HttpResponse& res);
    void HandlePostConfig(const HttpRequest& req, HttpResponse& res);
    void HandleStatus(const HttpRequest& req, HttpResponse& res);

    std::string config_path_;
    Config& cfg_;
    std::function<void(const Config&)> on_config_saved_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_CONFIG_SERVER_H
