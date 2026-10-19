#include "timer_tool.h"

#include <cJSON.h>
#include <sstream>

#include "mcp/tools/tool_args.h"

namespace xzcli {

void TimerTools::Register(McpServer& server) {
    TimerScheduler* timers = timers_;
    std::function<void()> on_changed = on_changed_;

    auto* set_timer = new McpTool(
        "self.timer.set_timer",
        "创建一个倒计时提醒（duration_s 秒后响铃）。用于“X 分钟后提醒我”。");
    set_timer->AddIntParam("duration_s", "倒计时时长（秒），1-86400", 1, 86400, true);
    set_timer->AddParam("label", "string", "提醒内容/名称（可选）", false);
    set_timer->SetCallback([timers, on_changed](
                               const std::map<std::string, McpArg>& args) -> McpResult {
        int sec = ArgInt(args, "duration_s", 0);
        std::string label = ArgStr(args, "label");
        const int64_t now = NowEpochMs();
        int id = timers->SetTimer(sec, label, now);
        if (on_changed) on_changed();
        std::ostringstream os;
        os << "{\"ok\":true,\"id\":" << id << ",\"fire_at_ms\":"
           << (now + static_cast<int64_t>(sec) * 1000) << "}";
        return {false, os.str()};
    });
    server.RegisterTool(set_timer);

    auto* set_alarm = new McpTool(
        "self.timer.set_alarm",
        "创建一个闹钟。time 为 24 小时制 \"HH:MM\"，取下一次到来时刻；daily=true 表示每天重复。"
        "用于“明早 7 点叫我”“每天 8 点提醒我”。");
    set_alarm->AddParam("time", "string", "时间，24 小时制 HH:MM（如 07:30）", true);
    set_alarm->AddBoolParam("daily", "true=每天重复，false=仅一次（默认）", false);
    set_alarm->AddParam("label", "string", "闹钟名称（可选）", false);
    set_alarm->SetCallback([timers, on_changed](
                               const std::map<std::string, McpArg>& args) -> McpResult {
        std::string time = ArgStr(args, "time");
        bool daily = ArgBool(args, "daily", false);
        std::string label = ArgStr(args, "label");
        int id = timers->SetAlarm(time, daily, label, NowEpochMs());
        if (id < 0) {
            return {true, "time 格式错误，应为 HH:MM"};
        }
        if (on_changed) on_changed();
        std::ostringstream os;
        os << "{\"ok\":true,\"id\":" << id << "}";
        return {false, os.str()};
    });
    server.RegisterTool(set_alarm);

    auto* list = new McpTool("self.timer.list", "列出所有定时器/闹钟（含剩余秒数）。");
    list->SetCallback([timers](const std::map<std::string, McpArg>&) -> McpResult {
        return {false, timers->ListJson(NowEpochMs())};
    });
    server.RegisterTool(list);

    auto* cancel = new McpTool("self.timer.cancel", "按 id 取消一个定时器/闹钟。");
    cancel->AddIntParam("id", "定时器 id", 1, 1 << 30, true);
    cancel->SetCallback([timers, on_changed](
                            const std::map<std::string, McpArg>& args) -> McpResult {
        if (!timers->Cancel(ArgInt(args, "id", 0))) {
            return {true, "未找到该 id"};
        }
        if (on_changed) on_changed();
        return {false, "{\"ok\":true}"};
    });
    server.RegisterTool(cancel);

    auto* cancel_all = new McpTool("self.timer.cancel_all", "取消所有定时器/闹钟。");
    cancel_all->SetCallback([timers, on_changed](
                                const std::map<std::string, McpArg>&) -> McpResult {
        int n = timers->CancelAll();
        if (on_changed) on_changed();
        std::ostringstream os;
        os << "{\"ok\":true,\"cancelled\":" << n << "}";
        return {false, os.str()};
    });
    server.RegisterTool(cancel_all);
}

}  // namespace xzcli
