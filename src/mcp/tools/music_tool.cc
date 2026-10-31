#include "music_tool.h"

#include "cJSON.h"
#include "mcp/tools/tool_args.h"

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

// Metadata is only for the status page, so keep it small and display-safe:
// trim surrounding whitespace/control bytes, drop meaningless values (empty, or
// only '?' as seen in some files' broken ID3 tags), and cap the byte length on
// a UTF-8 boundary.
std::string CleanDisplayText(const std::string& in) {
    auto is_space = [](unsigned char c) { return c <= 0x20 || c == 0x7f; };
    size_t begin = 0;
    size_t end = in.size();
    while (begin < end && is_space(static_cast<unsigned char>(in[begin]))) begin++;
    while (end > begin && is_space(static_cast<unsigned char>(in[end - 1]))) end--;
    // JSON null/undefined reaches a tool as a string; treat it as absent.
    if ((end - begin == 4 && in.compare(begin, 4, "null") == 0) ||
        (end - begin == 9 && in.compare(begin, 9, "undefined") == 0)) {
        return std::string();
    }
    bool meaningful = false;
    for (size_t i = begin; i < end; i++) {
        const char c = in[i];
        if (c != '?' && c != ' ' && c != '\t') {
            meaningful = true;
            break;
        }
    }
    if (!meaningful) {
        return std::string();
    }
    constexpr size_t kMaxBytes = 160;
    size_t len = end - begin;
    if (len > kMaxBytes) {
        len = kMaxBytes;
        while (len > 0 &&
               (static_cast<unsigned char>(in[begin + len]) & 0xC0) == 0x80) {
            len--;
        }
    }
    return in.substr(begin, len);
}

// Read a string-or-array-of-strings argument into |out|.
void ReadStringOrArray(const std::map<std::string, McpArg>& args, const char* key,
                       std::vector<std::string>& out) {
    auto it = args.find(key);
    if (it == args.end()) {
        return;
    }
    if (it->second.is_string) {
        out.push_back(it->second.str);
    } else if (it->second.is_array && it->second.is_string_array) {
        out = it->second.strings;
    }
}
}  // namespace

McpTool* MusicTools::MakePlayTool() {
    IMediaPlayer* player = player_;
    auto* tool = new McpTool(
        "self.music.play",
        "播放音乐。url 可以是单个 mp3 地址，也可以是按顺序播放的 URL 数组（自动续播，"
        "整张列表播完才发送 music.finished）。可选 title/artist 为曲目元信息，"
        "与 url 顺序一一对应（可传字符串或字符串数组），状态页用于显示歌名/歌手；"
        "缺省时状态页只显示“播放中”。");
    tool->AddStringOrArrayParam("url", "mp3 地址，或按顺序播放的 mp3 地址数组", true);
    tool->AddStringOrArrayParam(
        "title", "歌曲名，与 url 顺序一一对应（可选；没有元信息时省略）", false);
    tool->AddStringOrArrayParam(
        "artist", "歌手，与 url 顺序一一对应（可选；没有元信息时省略）", false);
    tool->SetCallback([player](const std::map<std::string, McpArg>& args) -> McpResult {
        // Accept both a single URL (backward compatible) and a URL array.
        std::vector<std::string> urls;
        std::vector<std::string> titles;
        std::vector<std::string> artists;
        ReadStringOrArray(args, "url", urls);
        ReadStringOrArray(args, "title", titles);
        ReadStringOrArray(args, "artist", artists);
        if (urls.empty()) {
            return {true, "缺少 url 参数"};
        }
        std::vector<MediaTrack> tracks;
        tracks.reserve(urls.size());
        for (size_t i = 0; i < urls.size(); i++) {
            MediaTrack track;
            track.url = urls[i];
            if (i < titles.size()) {
                track.title = CleanDisplayText(titles[i]);
            }
            if (i < artists.size()) {
                track.artist = CleanDisplayText(artists[i]);
            }
            tracks.push_back(std::move(track));
        }
        if (!player->PlayTracks(tracks)) {
            return {true, "播放失败: " + urls.front()};
        }
        if (urls.size() == 1) {
            return {false, "ok"};
        }
        return {false, "ok: 播放列表 " + std::to_string(urls.size()) + " 首"};
    });
    // PlayList() opens the HTTP stream synchronously (DNS/connect/headers),
    // which can take long: run it off the event loop thread.
    tool->SetAsync();
    return tool;
}

McpTool* MusicTools::MakeStatusTool() {
    IMediaPlayer* player = player_;
    auto* tool = new McpTool(
        "self.music.get_status",
        "查询音乐播放状态（state/url/title/artist/position_ms/index/total）。");
    tool->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        cJSON* root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "state", StateName(player->State()).c_str());
        cJSON_AddStringToObject(root, "url", player->CurrentUrl().c_str());
        cJSON_AddStringToObject(root, "title", player->CurrentTitle().c_str());
        cJSON_AddStringToObject(root, "artist", player->CurrentArtist().c_str());
        cJSON_AddNumberToObject(root, "position_ms", player->PositionMs());
        cJSON_AddNumberToObject(root, "index", player->PlaylistIndex());
        cJSON_AddNumberToObject(root, "total", player->PlaylistSize());
        char* str = cJSON_PrintUnformatted(root);
        std::string out = str ? str : "{}";
        if (str) cJSON_free(str);
        cJSON_Delete(root);
        return {false, out};
    });
    return tool;
}

void MusicTools::Register(McpServer& server) {
    IMediaPlayer* player = player_;
    server.RegisterTool(MakePlayTool());

    auto* pause = new McpTool("self.music.pause", "暂停当前音乐。");
    pause->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        player->Pause();
        return {false, "ok"};
    });
    server.RegisterTool(pause);

    auto* resume = new McpTool("self.music.resume", "继续播放暂停的音乐。");
    resume->SetCallback([player](const std::map<std::string, McpArg>&) -> McpResult {
        player->Resume();
        return {false, "ok"};
    });
    server.RegisterTool(resume);

    auto* stop = new McpTool("self.music.stop", "停止播放音乐并清空缓冲。");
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
