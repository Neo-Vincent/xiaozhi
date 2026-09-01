#include "bluetooth_tool.h"

#include <sstream>

namespace xzcli {

BluetoothTools::BluetoothTools(IBluetooth* bt) : bt_(bt) {}

namespace {
std::string GetStr(const std::map<std::string, McpArg>& args, const char* key,
                   const std::string& def = "") {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_string) {
        return it->second.str;
    }
    return def;
}

int GetInt(const std::map<std::string, McpArg>& args, const char* key, int def) {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_number) {
        return static_cast<int>(it->second.num);
    }
    return def;
}

// All tools funnel through this helper so a missing/unavailable controller
// produces a consistent error.
McpResult Guard(IBluetooth* bt) {
    if (bt == nullptr || !bt->Available()) {
        return {true, "当前环境无蓝牙（非 Android APK）"};
    }
    return {false, ""};
}
}  // namespace

void BluetoothTools::Register(McpServer& server) {
    IBluetooth* bt = bt_;

    auto* status = new McpTool("bt.status", "查询蓝牙适配器状态、已配对与已连接设备。");
    status->SetCallback([bt](const std::map<std::string, McpArg>&) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        return {false, bt->StatusJson()};
    });
    server.RegisterTool(status);

    auto* enable = new McpTool("bt.enable", "开启蓝牙适配器。");
    enable->SetCallback([bt](const std::map<std::string, McpArg>&) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        return {false, bt->Enable() ? "ok" : "开启蓝牙失败"};
    });
    server.RegisterTool(enable);

    auto* disable = new McpTool("bt.disable", "关闭蓝牙适配器。");
    disable->SetCallback([bt](const std::map<std::string, McpArg>&) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        return {false, bt->Disable() ? "ok" : "关闭蓝牙失败"};
    });
    server.RegisterTool(disable);

    auto* discoverable = new McpTool(
        "bt.discoverable",
        "让本设备进入可被发现状态（供手机配对）。seconds 为可被发现时长（秒），"
        "0 表示一直可被发现（直到设备关闭）。");
    discoverable->AddParam("seconds", "integer", "可被发现时长（秒），0=不限时", false);
    discoverable->SetCallback([bt](const std::map<std::string, McpArg>& args) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        int seconds = GetInt(args, "seconds", 120);
        if (!bt->SetDiscoverable(seconds)) {
            return {true, "设置可发现失败"};
        }
        std::ostringstream os;
        os << "ok, 可被发现 " << (seconds <= 0 ? "不限时" : std::to_string(seconds) + " 秒");
        return {false, os.str()};
    });
    discoverable->SetAsync();
    server.RegisterTool(discoverable);

    auto* scan = new McpTool("bt.scan", "扫描附近蓝牙设备，返回设备列表。");
    scan->AddParam("timeout_ms", "integer", "扫描时长（毫秒），默认 12000", false);
    scan->SetCallback([bt](const std::map<std::string, McpArg>& args) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        int ms = GetInt(args, "timeout_ms", 12000);
        if (ms < 1000) ms = 1000;
        if (ms > 60000) ms = 60000;
        return {false, bt->ScanJson(ms)};
    });
    // A BT scan blocks the tool thread for seconds up to 60 s: run async.
    scan->SetAsync();
    server.RegisterTool(scan);

    auto* pair = new McpTool("bt.pair", "与指定 MAC 地址的设备发起配对。");
    pair->AddParam("mac", "string", "蓝牙设备 MAC 地址（如 12:34:56:78:9A:BC）", true);
    pair->SetCallback([bt](const std::map<std::string, McpArg>& args) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        std::string mac = GetStr(args, "mac");
        if (mac.empty()) {
            return {true, "缺少 mac 参数"};
        }
        return {false, bt->Pair(mac)};
    });
    server.RegisterTool(pair);

    auto* unpair = new McpTool("bt.unpair", "解除与指定 MAC 地址设备的配对。");
    unpair->AddParam("mac", "string", "蓝牙设备 MAC 地址", true);
    unpair->SetCallback([bt](const std::map<std::string, McpArg>& args) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        std::string mac = GetStr(args, "mac");
        if (mac.empty()) {
            return {true, "缺少 mac 参数"};
        }
        return {false, bt->Unpair(mac)};
    });
    server.RegisterTool(unpair);

    auto* disconnect = new McpTool("bt.disconnect", "断开与指定 MAC 地址设备的蓝牙连接。");
    disconnect->AddParam("mac", "string", "蓝牙设备 MAC 地址", true);
    disconnect->SetCallback([bt](const std::map<std::string, McpArg>& args) -> McpResult {
        McpResult g = Guard(bt);
        if (g.is_error) {
            return g;
        }
        std::string mac = GetStr(args, "mac");
        if (mac.empty()) {
            return {true, "缺少 mac 参数"};
        }
        return {false, bt->Disconnect(mac)};
    });
    server.RegisterTool(disconnect);
}

}  // namespace xzcli
