#include "wifi_tool.h"

namespace xzcli {

void WifiTools::Register(McpServer& server) {
    JsonProvider status = status_json_;
    auto* tool = new McpTool(
        "self.wifi.get_status",
        "查询 WiFi 网络状态：是否连接、SSID、IP 地址、是否处于配网热点模式等。");
    tool->SetCallback([status](const std::map<std::string, McpArg>&) -> McpResult {
        if (!status) {
            return {true, "{\"available\":false}"};
        }
        return {false, status()};
    });
    server.RegisterTool(tool);
}

}  // namespace xzcli
