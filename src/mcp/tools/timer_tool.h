#ifndef XIAOZHI_CLI_TIMER_TOOL_H
#define XIAOZHI_CLI_TIMER_TOOL_H

#include <functional>

#include "mcp/mcp_server.h"
#include "timer.h"

namespace xzcli {

// Registers the self.timer.* MCP tools on a McpServer. The scheduler is injected
// (dependency injection); `on_changed` is invoked after a timer is created or
// removed so the app can persist the config.
class TimerTools {
public:
    TimerTools(TimerScheduler* timers, std::function<void()> on_changed)
        : timers_(timers), on_changed_(std::move(on_changed)) {}

    void Register(McpServer& server);

private:
    TimerScheduler* timers_;
    std::function<void()> on_changed_;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_TIMER_TOOL_H
