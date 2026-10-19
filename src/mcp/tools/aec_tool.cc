#include "aec_tool.h"

#include <sstream>

namespace xzcli {

void AecTools::Register(McpServer& server) {
    auto run = run_calib_;
    auto* tool = new McpTool(
        "self.aec.calibrate",
        "重新校准 AEC 回声路径延迟：播放测试音并测量麦克风回波延迟。"
        "不同设备硬件延迟不同，换设备后应重新校准。返回校准得到的延迟毫秒数。");
    tool->SetCallback([run](const std::map<std::string, McpArg>&) -> McpResult {
        std::string error;
        int delay = run(&error);
        if (delay < 0) {
            std::ostringstream os;
            os << "{\"ok\":false,\"error\":\"校准失败";
            if (!error.empty()) {
                os << ":" << error;
            }
            os << "\"}";
            return {true, os.str()};
        }
        std::ostringstream os;
        os << "{\"ok\":true,\"aec_render_delay_ms\":" << delay << "}";
        return {false, os.str()};
    });
    // Calibration blocks ~6 s (up to 12 s safety): run it off the event loop.
    tool->SetAsync();
    // Privileged: it raises the volume and plays a burst; keep it out of the
    // AI-visible tool list (companion app / user triggers it).
    tool->SetUserOnly();
    server.RegisterTool(tool);
}

}  // namespace xzcli
