#include "music_tool.h"

#include <sstream>

namespace xzcli {

MusicTools::MusicTools(IMediaPlayer* player) : player_(player) {}

namespace {
std::string StateName(IMediaPlayer::PlayerState s) {
    switch (s) {
        case IMediaPlayer::PlayerState::kIdle: return "idle";
        case IMediaPlayer::PlayerState::kPlaying: return "playing";
        case IMediaPlayer::PlayerState::kPaused: return "paused";
    }
    return "idle";
}

std::string GetStr(const std::map<std::string, McpArg>& args, const char* key) {
    auto it = args.find(key);
    if (it != args.end() && it->second.is_string) {
        return it->second.str;
    }
    return "";
}
}  // namespace

McpTool* MusicTools::MakePlayTool() {
    IMediaPlayer* player = player_;
    auto* tool = new McpTool("music.play", "播放音乐。url 为可直接下载的 mp3 音频地址。");
    tool->AddParam("url", "string", "音乐文件 URL（mp3）", true);
    tool->SetCallback([player](const std::map<std::string, McpArg>& args) -> McpResult {
        std::string url = GetStr(args, "url");
        if (url.empty()) {
            return {true, "缺少 url 参数"};
        }
        if (!player->Play(url)) {
            return {true, "播放失败: " + url};
        }
        return {false, "ok"};
    });
    // Play() opens the HTTP stream synchronously (DNS/connect/headers), which
    // can take long: run it off the event loop thread.
    tool->SetAsync();
    return tool;
}

McpTool* MusicTools::MakeStatusTool() {
    IMediaPlayer* player = player_;
    auto* tool = new McpTool("music.get_status", "查询音乐播放状态（state/url）。");
    tool->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        std::ostringstream os;
        os << "{\"state\":\"" << StateName(player->State())
           << "\",\"url\":\"" << player->CurrentUrl() << "\"}";
        return {false, os.str()};
    });
    return tool;
}

void MusicTools::Register(McpServer& server) {
    IMediaPlayer* player = player_;
    server.RegisterTool(MakePlayTool());

    auto* pause = new McpTool("music.pause", "暂停当前音乐。");
    pause->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        player->Pause();
        return {false, "ok"};
    });
    server.RegisterTool(pause);

    auto* resume = new McpTool("music.resume", "继续播放暂停的音乐。");
    resume->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        player->Resume();
        return {false, "ok"};
    });
    server.RegisterTool(resume);

    auto* stop = new McpTool("music.stop", "停止播放音乐并清空缓冲。");
    stop->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        player->Stop();
        return {false, "ok"};
    });
    // Stop() joins the decode/output threads (may recreate the ~10 s recv
    // timeout): run it off the event loop thread.
    stop->SetAsync();
    server.RegisterTool(stop);

    server.RegisterTool(MakeStatusTool());
}

}  // namespace xzcli
