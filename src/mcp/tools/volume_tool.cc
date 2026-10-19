#include "volume_tool.h"

#include <sstream>

#include "mcp/tools/tool_args.h"

namespace xzcli {

namespace {
std::string VolumeJson(int volume, bool muted) {
    std::ostringstream os;
    os << "{\"volume\":" << volume << ",\"muted\":" << (muted ? "true" : "false") << "}";
    return os.str();
}
}  // namespace

void VolumeTools::Register(McpServer& server) {
    IntGetter get = get_volume_;
    IntSetter set = set_volume_;
    BoolGetter get_mute = get_mute_;
    BoolSetter set_mute = set_mute_;

    auto* set_tool = new McpTool("self.audio_speaker.set_volume",
                                 "设置播放音量（0-100，设备系统音量）。");
    set_tool->AddIntParam("volume", "音量 0-100", 0, 100, true);
    set_tool->SetCallback([get, set, get_mute](const std::map<std::string, McpArg>& args) -> McpResult {
        int v = ArgInt(args, "volume", 50);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        set(v);
        return {false, VolumeJson(get(), get_mute())};
    });
    server.RegisterTool(set_tool);

    auto* get_tool = new McpTool("self.audio_speaker.get_volume",
                                 "查询当前播放音量（0-100，设备系统音量）。");
    get_tool->SetCallback([get, get_mute](const std::map<std::string, McpArg>&) -> McpResult {
        return {false, VolumeJson(get(), get_mute())};
    });
    server.RegisterTool(get_tool);

    auto* adjust = new McpTool(
        "self.audio_speaker.adjust_volume",
        "在当前音量基础上增减（delta 为正调大、为负调小；用于“大声一点/小声一点”）。");
    adjust->AddIntParam("delta", "音量变化量（-100..100）", -100, 100, true);
    adjust->SetCallback([get, set, get_mute](const std::map<std::string, McpArg>& args) -> McpResult {
        int v = get() + ArgInt(args, "delta", 0);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        set(v);
        return {false, VolumeJson(get(), get_mute())};
    });
    server.RegisterTool(adjust);

    auto* mute = new McpTool("self.audio_speaker.set_mute",
                             "静音或取消静音。muted=true 静音（记住当前音量），false 恢复。");
    mute->AddBoolParam("muted", "true=静音，false=取消静音", true);
    mute->SetCallback([get_mute, set_mute](
                          const std::map<std::string, McpArg>& args) -> McpResult {
        set_mute(ArgBool(args, "muted", false));
        return {false, std::string("{\"muted\":") + (get_mute() ? "true}" : "false}")};
    });
    server.RegisterTool(mute);

    auto* get_mute_tool = new McpTool("self.audio_speaker.get_mute",
                                      "查询当前是否静音（以及当前音量）。");
    get_mute_tool->SetCallback([get, get_mute](const std::map<std::string, McpArg>&) -> McpResult {
        return {false, VolumeJson(get(), get_mute())};
    });
    server.RegisterTool(get_mute_tool);
}

}  // namespace xzcli
