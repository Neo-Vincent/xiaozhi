#ifndef XIAOZHI_CLI_WIFI_TOOL_H
#define XIAOZHI_CLI_WIFI_TOOL_H

#include <functional>
#include <string>

#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the read-only self.wifi.get_status tool. WiFi provisioning
// (connecting / hotspot) stays a user-only web-UI flow; the AI only reads
// status (connected, SSID, IP).
class WifiTools {
public:
    using JsonProvider = std::function<std::string()>;

    explicit WifiTools(JsonProvider status_json) : status_json_(std::move(status_json)) {}

    void Register(McpServer& server);

private:
    JsonProvider status_json_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_WIFI_TOOL_H
