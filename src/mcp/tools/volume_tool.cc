#include "volume_tool.h"

#include <sstream>

namespace xzcli {

VolumeTools::VolumeTools(AudioIO* audio) : audio_(audio) {}

namespace {
int GetInt(const std::map<std::string, McpArg>& args, const char* key, int def) {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_number) {
        return static_cast<int>(it->second.num);
    }
    return def;
}
}  // namespace

McpTool* VolumeTools::MakeSetTool() {
    AudioIO* audio = audio_;
    auto* tool = new McpTool("volume.set", "设置音响播放音量（0-100）。");
    tool->AddParam("volume", "integer", "音量 0-100", true);
    tool->SetCallback([audio](const std::map<std::string, McpArg>& args) -> McpResult {
        int v = GetInt(args, "volume", 20);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        if (audio) {
            audio->SetVolume(v);
        }
        std::ostringstream os;
        os << "{\"volume\":" << (audio ? audio->Volume() : v) << "}";
        return {false, os.str()};
    });
    return tool;
}

McpTool* VolumeTools::MakeGetTool() {
    AudioIO* audio = audio_;
    auto* tool = new McpTool("volume.get", "查询音响当前音量（0-100）。");
    tool->SetCallback([audio](const std::map<std::string, McpArg>&) -> McpResult {
        std::ostringstream os;
        os << "{\"volume\":" << (audio ? audio->Volume() : 20) << "}";
        return {false, os.str()};
    });
    return tool;
}

void VolumeTools::Register(McpServer& server) {
    server.RegisterTool(MakeSetTool());
    server.RegisterTool(MakeGetTool());
}

}  // namespace xzcli
