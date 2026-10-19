#include "led_tool.h"

#include <cctype>
#include <cstdlib>

#include "mcp/tools/tool_args.h"

namespace xzcli {

LedTools::LedTools(ILedController* led, std::function<LedScene()> scene_of)
    : led_(led), scene_of_(std::move(scene_of)) {}

namespace {
std::string StatusOf(ILedController* led, const std::function<LedScene()>& scene_of) {
    if (led == nullptr || !led->Available()) {
        return "{\"available\":false}";
    }
    return led->StatusJson(scene_of ? scene_of() : LedScene::kIdle);
}

// Parse "RRGGBB" (a leading '#') is tolerated into 0xRRGGBB. Returns false on
// malformed input.
bool ParseHexColor(const std::string& s, uint32_t* out) {
    std::string h = s;
    if (!h.empty() && h[0] == '#') {
        h.erase(0, 1);
    }
    if (h.size() != 6) {
        return false;
    }
    for (char c : h) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) {
            return false;
        }
    }
    *out = static_cast<uint32_t>(std::strtoul(h.c_str(), nullptr, 16));
    return true;
}

int KeepBrightness(ILedController* led) {
    int b = led->ManualBrightness();
    return b > 0 ? b : 50;
}

uint32_t KeepColor(ILedController* led) {
    uint32_t c = led->ManualRgb();
    return c != 0 ? c : 0xFFFFFF;
}
}  // namespace

void LedTools::Register(McpServer& server) {
    ILedController* led = led_;
    std::function<LedScene()> scene_of = scene_of_;

    auto* enable = new McpTool("self.led.set_enabled",
                               "开启/关闭灯光功能。关闭后灯熄灭；开启后恢复自动状态灯效。");
    enable->AddBoolParam("enabled", "true=开启灯光，false=关闭", true);
    enable->SetCallback([led, scene_of](const std::map<std::string, McpArg>& args) -> McpResult {
        if (led == nullptr || !led->SetEnabled(ArgBool(args, "enabled", true))) {
            return {true, "{\"ok\":false,\"error\":\"led unavailable\"}"};
        }
        return {false, StatusOf(led, scene_of)};
    });
    server.RegisterTool(enable);

    auto* status = new McpTool(
        "self.led.get_status",
        "查询灯光状态（开关、模式 auto/manual、场景、颜色 RRGGBB、亮度）。");
    status->SetCallback([led, scene_of](const std::map<std::string, McpArg>&) -> McpResult {
        if (led == nullptr) {
            return {true, "{\"ok\":false,\"error\":\"led unavailable\"}"};
        }
        return {false, StatusOf(led, scene_of)};
    });
    server.RegisterTool(status);

    auto* color = new McpTool("self.led.set_color",
                              "设置灯光颜色（手动模式），保持当前亮度。color 为 RRGGBB。");
    color->AddParam("color", "string", "颜色，RRGGBB（如 FF0000 红）", true);
    color->SetCallback([led, scene_of](const std::map<std::string, McpArg>& args) -> McpResult {
        if (led == nullptr) {
            return {true, "{\"ok\":false,\"error\":\"led unavailable\"}"};
        }
        uint32_t rgb = 0;
        if (!ParseHexColor(ArgStr(args, "color"), &rgb)) {
            return {true, "color 格式错误，应为 RRGGBB"};
        }
        led->SetEnabled(true);
        led->SetManual(rgb, KeepBrightness(led));
        return {false, StatusOf(led, scene_of)};
    });
    server.RegisterTool(color);

    auto* brightness = new McpTool(
        "self.led.set_brightness", "设置灯光亮度（手动模式，0-100），保持当前颜色。");
    brightness->AddIntParam("brightness", "亮度 0-100", 0, 100, true);
    brightness->SetCallback([led, scene_of](const std::map<std::string, McpArg>& args) -> McpResult {
        if (led == nullptr) {
            return {true, "{\"ok\":false,\"error\":\"led unavailable\"}"};
        }
        int b = ArgInt(args, "brightness", 50);
        if (b < 0) b = 0;
        if (b > 100) b = 100;
        led->SetEnabled(true);
        led->SetManual(KeepColor(led), b);
        return {false, StatusOf(led, scene_of)};
    });
    server.RegisterTool(brightness);

    auto* mode = new McpTool("self.led.set_mode",
                             "切换灯光模式：auto=随设备状态自动，manual=手动颜色/亮度，off=熄灭。");
    mode->AddEnumParam("mode", "灯光模式", {"auto", "manual", "off"}, true);
    mode->SetCallback([led, scene_of](const std::map<std::string, McpArg>& args) -> McpResult {
        if (led == nullptr) {
            return {true, "{\"ok\":false,\"error\":\"led unavailable\"}"};
        }
        std::string m = ArgStr(args, "mode");
        if (m == "auto") {
            led->SetEnabled(true);
            led->SetAuto();
        } else if (m == "manual") {
            led->SetEnabled(true);
            led->SetManual(KeepColor(led), KeepBrightness(led));
        } else {  // off
            led->SetEnabled(false);
        }
        return {false, StatusOf(led, scene_of)};
    });
    server.RegisterTool(mode);
}

}  // namespace xzcli
