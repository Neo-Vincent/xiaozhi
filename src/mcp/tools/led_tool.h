#ifndef XIAOZHI_CLI_LED_TOOL_H
#define XIAOZHI_CLI_LED_TOOL_H

#include <functional>

#include "mcp/led.h"
#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the led.* MCP tools on a McpServer. The LED controller is injected
// (dependency injection) so the MCP module stays decoupled from the core. The
// tools let the assistant turn the LED feature on/off and query its status.
class LedTools {
public:
    // led is borrowed; must outlive the server that holds these tools.
    // scene_of supplies the current device scene (mapped by the app).
    LedTools(ILedController* led, std::function<LedScene()> scene_of);

    void Register(McpServer& server);

private:
    McpTool* MakeEnableTool(bool enable);
    McpTool* MakeStatusTool();

    ILedController* led_;
    std::function<LedScene()> scene_of_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_LED_TOOL_H
