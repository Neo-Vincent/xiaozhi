#include "led_tool.h"

#include <sstream>

namespace xzcli {

LedTools::LedTools(ILedController* led, std::function<LedScene()> scene_of)
    : led_(led), scene_of_(std::move(scene_of)) {}

McpTool* LedTools::MakeEnableTool(bool enable) {
    ILedController* led = led_;
    const char* name = enable ? "led.enable" : "led.disable";
    const char* desc = enable ? "开启灯光功能（呼吸灯随设备状态和音频亮度变化）。"
                              : "关闭灯光功能（灯熄灭）。";
    auto* tool = new McpTool(name, desc);
    tool->SetCallback([led, enable](const std::map<std::string, McpArg>&) -> McpResult {
        std::ostringstream os;
        if (led == nullptr || !led->SetEnabled(enable)) {
            os << "{\"ok\":false,\"error\":\"led unavailable\"}";
            return {true, os.str()};
        }
        os << "{\"ok\":true,\"enabled\":" << (enable ? "true" : "false") << "}";
        return {false, os.str()};
    });
    return tool;
}

McpTool* LedTools::MakeStatusTool() {
    ILedController* led = led_;
    std::function<LedScene()> scene_of = scene_of_;
    auto* tool = new McpTool("led.status", "查询灯光当前状态（开关、模式、场景、颜色、亮度）。");
    tool->SetCallback([led, scene_of](const std::map<std::string, McpArg>&) -> McpResult {
        if (led == nullptr) {
            return {true, "{\"ok\":false,\"error\":\"led unavailable\"}"};
        }
        return {false, led->StatusJson(scene_of ? scene_of() : LedScene::kIdle)};
    });
    return tool;
}

void LedTools::Register(McpServer& server) {
    server.RegisterTool(MakeEnableTool(true));
    server.RegisterTool(MakeEnableTool(false));
    server.RegisterTool(MakeStatusTool());
}

}  // namespace xzcli
