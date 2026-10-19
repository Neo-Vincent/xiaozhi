#include "device_tool.h"

namespace xzcli {

void DeviceTools::Register(McpServer& server) {
    JsonProvider status = status_json_;
    JsonProvider system = system_info_json_;

    auto* device_status = new McpTool(
        "self.get_device_status",
        "获取设备实时状态：当前音量/静音、音乐播放、灯光、蓝牙、WiFi 网络与 IP、"
        "系统负载、固件版本等。\n"
        "用途：\n"
        "1. 回答关于设备当前状态的问题（如“现在音量多少”“连的是哪个 WiFi”）；\n"
        "2. 作为控制设备前的第一步（如调节音量、开关灯之前先了解现状）。");
    device_status->SetCallback([status](const std::map<std::string, McpArg>&) -> McpResult {
        if (!status) {
            return {true, "{\"error\":\"unavailable\"}"};
        }
        return {false, status()};
    });
    // Reading bt/wifi goes through JNI on the APK: run off the event loop.
    device_status->SetAsync();
    server.RegisterTool(device_status);

    auto* system_info = new McpTool(
        "self.get_system_info",
        "获取系统信息：设备型号、固件版本、设备 ID、运行时长、内存与 CPU 占用。");
    system_info->SetCallback([system](const std::map<std::string, McpArg>&) -> McpResult {
        if (!system) {
            return {true, "{\"error\":\"unavailable\"}"};
        }
        return {false, system()};
    });
    server.RegisterTool(system_info);
}

}  // namespace xzcli
