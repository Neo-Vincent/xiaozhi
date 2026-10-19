#include "session_tool.h"

namespace xzcli {

void SessionTools::Register(McpServer& server) {
    std::function<void()> end = end_;
    std::function<void()> stop_speaking = stop_speaking_;

    // Session control: the server calls this when the conversation should end
    // (e.g. the user said goodbye), instead of the device guessing from tts.
    auto* session_end = new McpTool(
        "self.session.end",
        "结束当前对话会话（用户明确说再见/拜拜时调用，设备回到待机）。");
    session_end->SetCallback([end](const std::map<std::string, McpArg>&) -> McpResult {
        if (end) end();
        return {false, "ok"};
    });
    server.RegisterTool(session_end);

    // Interrupt the assistant mid-reply ("别说了/停一下").
    auto* stop_tool = new McpTool(
        "self.session.stop_speaking",
        "立即停止助手当前的播报（用户说“别说了/停一下/闭嘴”时调用），回到聆听状态。");
    stop_tool->SetCallback([stop_speaking](const std::map<std::string, McpArg>&) -> McpResult {
        if (stop_speaking) stop_speaking();
        return {false, "ok"};
    });
    server.RegisterTool(stop_tool);
}

}  // namespace xzcli
