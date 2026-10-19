#ifndef XIAOZHI_CLI_DEVICE_TOOL_H
#define XIAOZHI_CLI_DEVICE_TOOL_H

#include <functional>
#include <string>

#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the aggregate device-information tools (self.get_device_status,
// self.get_system_info). The JSON is produced by the app and injected as
// callbacks so the MCP module stays decoupled from the core.
class DeviceTools {
public:
    using JsonProvider = std::function<std::string()>;

    DeviceTools(JsonProvider status_json, JsonProvider system_info_json)
        : status_json_(std::move(status_json)),
          system_info_json_(std::move(system_info_json)) {}

    void Register(McpServer& server);

private:
    JsonProvider status_json_;
    JsonProvider system_info_json_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_DEVICE_TOOL_H
