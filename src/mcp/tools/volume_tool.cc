#include "volume_tool.h"

#include <sstream>

namespace xzcli {

VolumeTools::VolumeTools(IVolumeController* sys_volume, AudioIO* audio)
    : sys_volume_(sys_volume), audio_(audio) {}

namespace {
int GetInt(const std::map<std::string, McpArg>& args, const char* key, int def) {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_number) {
        return static_cast<int>(it->second.num);
    }
    return def;
}

// The effective volume backend: the Android system volume when the controller
// is available, else the AudioIO software playback volume.
bool SystemVolumeActive(IVolumeController* sys_volume) {
    return sys_volume != nullptr && sys_volume->Available();
}

int CurrentVolume(IVolumeController* sys_volume, AudioIO* audio) {
    if (SystemVolumeActive(sys_volume)) {
        int v = sys_volume->Volume();
        if (v >= 0) return v;
    }
    return audio ? audio->Volume() : 50;
}

void SetVolume(IVolumeController* sys_volume, AudioIO* audio, int volume) {
    if (SystemVolumeActive(sys_volume)) {
        sys_volume->SetVolume(volume);
        return;
    }
    if (audio) {
        audio->SetVolume(volume);
    }
}
}  // namespace

McpTool* VolumeTools::MakeSetTool() {
    IVolumeController* sys = sys_volume_;
    AudioIO* audio = audio_;
    auto* tool = new McpTool("volume.set", "设置播放音量（0-100，设备系统音量）。");
    tool->AddParam("volume", "integer", "音量 0-100", true);
    tool->SetCallback([sys, audio](const std::map<std::string, McpArg>& args) -> McpResult {
        int v = GetInt(args, "volume", 50);
        if (v < 0) v = 0;
        if (v > 100) v = 100;
        SetVolume(sys, audio, v);
        std::ostringstream os;
        os << "{\"volume\":" << CurrentVolume(sys, audio) << "}";
        return {false, os.str()};
    });
    return tool;
}

McpTool* VolumeTools::MakeGetTool() {
    IVolumeController* sys = sys_volume_;
    AudioIO* audio = audio_;
    auto* tool = new McpTool("volume.get", "查询当前播放音量（0-100，设备系统音量）。");
    tool->SetCallback([sys, audio](const std::map<std::string, McpArg>&) -> McpResult {
        std::ostringstream os;
        os << "{\"volume\":" << CurrentVolume(sys, audio) << "}";
        return {false, os.str()};
    });
    return tool;
}

void VolumeTools::Register(McpServer& server) {
    server.RegisterTool(MakeSetTool());
    server.RegisterTool(MakeGetTool());
}

}  // namespace xzcli
