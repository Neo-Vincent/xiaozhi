#ifndef XIAOZHI_CLI_SESSION_TOOL_H
#define XIAOZHI_CLI_SESSION_TOOL_H

#include <functional>

#include "mcp/mcp_server.h"

namespace xzcli {

// Registers the self.session.* control tools. The actions are injected as
// callbacks so the MCP module stays decoupled from the app's state machine.
class SessionTools {
public:
    SessionTools(std::function<void()> end, std::function<void()> stop_speaking)
        : end_(std::move(end)), stop_speaking_(std::move(stop_speaking)) {}

    void Register(McpServer& server);

private:
    std::function<void()> end_;
    std::function<void()> stop_speaking_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_SESSION_TOOL_H
