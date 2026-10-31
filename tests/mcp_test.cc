// MCP framework + tools unit test: exercises the JSON-RPC methods, schema
// validation, user-only filtering, pagination, and the music / volume / led /
// device / timer tools through mocks (dependency injection).
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "cJSON.h"
#include "mcp/mcp_server.h"
#include "mcp/media_player.h"
#include "mcp/led.h"
#include "mcp/tools/device_tool.h"
#include "mcp/tools/led_tool.h"
#include "mcp/tools/music_tool.h"
#include "mcp/tools/session_tool.h"
#include "mcp/tools/timer_tool.h"
#include "mcp/tools/volume_tool.h"
#include "mcp/tools/wifi_tool.h"
#include "timer.h"

using namespace xzcli;

namespace {
class MockPlayer : public IMediaPlayer {
public:
    bool PlayList(const std::vector<std::string>& urls) override {
        played_urls = urls;
        played_url = urls.empty() ? "" : urls.front();
        state_ = urls.empty() ? PlayerState::kIdle : PlayerState::kPlaying;
        return !urls.empty();
    }
    bool PlayTracks(const std::vector<MediaTrack>& tracks) override {
        played_tracks = tracks;
        std::vector<std::string> urls;
        urls.reserve(tracks.size());
        for (const auto& t : tracks) urls.push_back(t.url);
        return PlayList(urls);
    }
    void Pause() override { state_ = PlayerState::kPaused; }
    void Resume() override { state_ = PlayerState::kPlaying; }
    void Stop() override { state_ = PlayerState::kIdle; }
    PlayerState State() const override { return state_; }
    std::string CurrentUrl() const override { return played_url; }
    std::string CurrentTitle() const override {
        return played_tracks.empty() ? "" : played_tracks.front().title;
    }
    std::string CurrentArtist() const override {
        return played_tracks.empty() ? "" : played_tracks.front().artist;
    }
    int PositionMs() const override { return 1234; }
    bool Active() const override { return state_ != PlayerState::kIdle; }
    void SetStateObserver(StateObserver) override {}
    void SetTrackEndedCallback(TrackEndedCallback cb) override { ended_cb = std::move(cb); }
    void SetLevelObserver(LevelObserver) override {}
    void SetRenderReferenceCallback(RenderReferenceCallback) override {}
    PlayerState state_ = PlayerState::kIdle;
    std::string played_url;
    std::vector<std::string> played_urls;
    std::vector<MediaTrack> played_tracks;
    TrackEndedCallback ended_cb;
};

class MockLed : public ILedController {
public:
    bool Available() const override { return true; }
    bool SetEnabled(bool enabled) override { enabled_ = enabled; return true; }
    bool Enabled() const override { return enabled_; }
    bool ApplyScene(LedScene) override { return true; }
    void SetLevel(float) override {}
    bool SetManual(uint32_t rgb, int brightness) override {
        rgb_ = rgb; brightness_ = brightness; auto_ = false; enabled_ = true; return true;
    }
    bool SetAuto() override { auto_ = true; return true; }
    uint32_t ManualRgb() const override { return rgb_; }
    int ManualBrightness() const override { return brightness_; }
    bool Auto() const override { return auto_; }
    std::string StatusJson(LedScene) const override {
        char buf[96];
        snprintf(buf, sizeof(buf),
                 "{\"available\":true,\"enabled\":%s,\"mode\":\"%s\",\"color\":\"%06X\"}",
                 enabled_ ? "true" : "false", auto_ ? "auto" : "manual", rgb_);
        return buf;
    }
    void Shutdown() override {}
    bool enabled_ = true;
    bool auto_ = true;
    uint32_t rgb_ = 0xFFFFFF;
    int brightness_ = 50;
};

int ParseId(const std::string& s) {
    cJSON* r = cJSON_Parse(s.c_str());
    int id = -1;
    if (r) {
        cJSON* idj = cJSON_GetObjectItem(r, "id");
        if (cJSON_IsNumber(idj)) id = idj->valueint;
        cJSON_Delete(r);
    }
    return id;
}

int failures = 0;
void Check(bool ok, const char* what) {
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    } else {
        printf("ok: %s\n", what);
    }
}

// Extract the tool result text from a JSON-RPC reply (result.content[0].text),
// so assertions can match on the unescaped payload.
std::string ReplyText(const std::string& reply) {
    cJSON* r = cJSON_Parse(reply.c_str());
    std::string out;
    if (r) {
        cJSON* result = cJSON_GetObjectItem(r, "result");
        cJSON* content = result ? cJSON_GetObjectItem(result, "content") : nullptr;
        cJSON* first = content ? content->child : nullptr;
        cJSON* text = first ? cJSON_GetObjectItem(first, "text") : nullptr;
        if (cJSON_IsString(text)) {
            out = text->valuestring;
        }
        cJSON_Delete(r);
    }
    return out;
}
}  // namespace

int main() {
    MockPlayer player;
    MockLed led;
    TimerScheduler timers;
    int volume = 40;
    bool muted = false;

    McpServer server;
    server.SetServerInfo("xiaozhi-cli", "1.1.0");

    MusicTools music(&player);
    music.Register(server);
    VolumeTools vol([&]() { return volume; }, [&](int v) { volume = v; },
                    [&]() { return muted; }, [&](bool m) { muted = m; });
    vol.Register(server);
    LedTools led_tools(&led, []() { return LedScene::kIdle; });
    led_tools.Register(server);
    DeviceTools dev([]() { return std::string("{\"state\":\"idle\",\"volume\":40}"); },
                    []() { return std::string("{\"firmware\":\"1.1.0\"}"); });
    dev.Register(server);
    SessionTools sess([]() {}, []() {});
    sess.Register(server);
    WifiTools wifi([]() { return std::string("{\"available\":true,\"connected\":true}"); });
    wifi.Register(server);
    TimerTools timer_tools(&timers, []() {});
    timer_tools.Register(server);

    // A user-only tool + a big tool pair to force pagination.
    {
        auto* user = new McpTool("self.privileged.dummy", "user-only");
        user->SetUserOnly();
        server.RegisterTool(user);
        auto* big1 = new McpTool("self.big.one", std::string(5000, 'a'));
        server.RegisterTool(big1);
        auto* big2 = new McpTool("self.big.two", std::string(5000, 'b'));
        server.RegisterTool(big2);
    }

    std::mutex reply_mutex;
    std::string last_reply;
    std::atomic<bool> replied{false};
    server.OnReply([&](const std::string& r) {
        std::lock_guard<std::mutex> lk(reply_mutex);
        last_reply = r;
        replied = true;
    });
    auto get_reply = [&]() {
        std::lock_guard<std::mutex> lk(reply_mutex);
        return last_reply;
    };
    auto wait_reply = [&](int timeout_ms) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (replied.load()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };
    auto send_method = [&](const char* method, const char* params_json, int id) {
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
        cJSON_AddStringToObject(msg, "method", method);
        if (params_json && *params_json) {
            cJSON* p = cJSON_Parse(params_json);
            if (p) cJSON_AddItemToObject(msg, "params", p);
        }
        cJSON_AddNumberToObject(msg, "id", id);
        replied = false;
        server.HandleMessage(msg);
        cJSON_Delete(msg);
    };
    auto call = [&](const char* name, const char* args_json, int id) {
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
        cJSON_AddStringToObject(msg, "method", "tools/call");
        cJSON* params = cJSON_CreateObject();
        cJSON_AddStringToObject(params, "name", name);
        cJSON* args = (args_json && *args_json) ? cJSON_Parse(args_json) : cJSON_CreateObject();
        cJSON_AddItemToObject(params, "arguments", args ? args : cJSON_CreateObject());
        cJSON_AddItemToObject(msg, "params", params);
        cJSON_AddNumberToObject(msg, "id", id);
        replied = false;
        server.HandleMessage(msg);
        cJSON_Delete(msg);
    };

    // initialize: serverInfo + capabilities.tools object.
    send_method("initialize", "{}", 1);
    {
        std::string r = get_reply();
        Check(r.find("\"serverInfo\"") != std::string::npos &&
                  r.find("\"xiaozhi-cli\"") != std::string::npos,
              "initialize returns serverInfo");
        Check(r.find("\"tools\":{}") != std::string::npos,
              "initialize capabilities.tools is an object");
    }

    // tools/list default: no user-only tools; self.* tools present.
    send_method("tools/list", "{}", 2);
    {
        std::string r = get_reply();
        Check(r.find("self.music.play") != std::string::npos &&
                  r.find("self.get_device_status") != std::string::npos &&
                  r.find("self.led.set_color") != std::string::npos &&
                  r.find("self.timer.set_timer") != std::string::npos,
              "tools/list returns self.* tools");
        Check(r.find("self.privileged.dummy") == std::string::npos,
              "tools/list hides user-only tools by default");
    }

    // withUserTools: user-only tools appear.
    send_method("tools/list", "{\"withUserTools\":true}", 3);
    {
        std::string r = get_reply();
        Check(r.find("self.privileged.dummy") != std::string::npos,
              "tools/list withUserTools includes user-only tools");
    }

    // Schema: enum + minimum/maximum emitted.
    send_method("tools/list", "{}", 4);
    {
        std::string r = get_reply();
        Check(r.find("\"enum\":[\"auto\",\"manual\",\"off\"]") != std::string::npos,
              "led.set_mode schema has an enum");
        Check(r.find("\"minimum\":0") != std::string::npos,
              "integer params carry minimum");
        Check(r.find("\"anyOf\"") != std::string::npos,
              "music.play url schema accepts string or array");
    }

    // Pagination: the 5 KB tools force a nextCursor. Walk the cursor chain and
    // make sure every tool (including both big ones) is eventually returned.
    send_method("tools/list", "{}", 5);
    {
        auto next_cursor = [](const std::string& reply) -> std::string {
            cJSON* r = cJSON_Parse(reply.c_str());
            std::string cur;
            if (r) {
                cJSON* result = cJSON_GetObjectItem(r, "result");
                cJSON* nc = result ? cJSON_GetObjectItem(result, "nextCursor") : nullptr;
                if (cJSON_IsString(nc)) cur = nc->valuestring;
                cJSON_Delete(r);
            }
            return cur;
        };
        std::string first = get_reply();
        Check(first.find("\"nextCursor\"") != std::string::npos,
              "tools/list paginates oversized pages");
        std::string all = first;
        std::string cur = next_cursor(first);
        int guard = 0;
        while (!cur.empty() && guard++ < 10) {
            std::string params = "{\"cursor\":\"" + cur + "\"}";
            send_method("tools/list", params.c_str(), 100 + guard);
            std::string page = get_reply();
            all += page;
            cur = next_cursor(page);
        }
        Check(all.find("self.big.one") != std::string::npos &&
                  all.find("self.big.two") != std::string::npos,
              "walking nextCursor yields all tools");
    }

    // music.play (async).
    call("self.music.play", "{\"url\":\"http://example.com/song.mp3\"}", 10);
    if (!wait_reply(3000)) {
        Check(false, "async self.music.play produced a reply");
    }
    Check(player.played_url == "http://example.com/song.mp3",
          "self.music.play invokes the player");

    // music.play with a URL array: the whole playlist is handed to the player.
    call("self.music.play",
         "{\"url\":[\"http://example.com/a.mp3\",\"http://example.com/b.mp3\"]}", 12);
    if (!wait_reply(3000)) {
        Check(false, "async self.music.play (playlist) produced a reply");
    }
    Check(player.played_urls.size() == 2 &&
              player.played_urls[0] == "http://example.com/a.mp3" &&
              player.played_urls[1] == "http://example.com/b.mp3",
          "self.music.play passes the URL array through");

    // Optional per-track metadata is aligned with the URL list.
    call("self.music.play",
         "{\"url\":[\"http://example.com/a.mp3\",\"http://example.com/b.mp3\"],"
         "\"title\":[\"晴天\",\"十年\"],\"artist\":[\"周杰伦\",\"陈奕迅\"]}", 14);
    if (!wait_reply(3000)) {
        Check(false, "async self.music.play (metadata) produced a reply");
    }
    Check(player.played_tracks.size() == 2 &&
              player.played_tracks[0].title == "晴天" &&
              player.played_tracks[0].artist == "周杰伦" &&
              player.played_tracks[1].title == "十年" &&
              player.played_tracks[1].artist == "陈奕迅",
          "self.music.play passes per-track title/artist through");

    // Single-track metadata; get_status exposes it for the status page/server.
    call("self.music.play",
         "{\"url\":\"http://example.com/c.mp3\",\"title\":\"稻香\",\"artist\":\"周杰伦\"}",
         15);
    if (!wait_reply(3000)) {
        Check(false, "async self.music.play (single metadata) produced a reply");
    }
    Check(player.played_tracks.size() == 1 &&
              player.played_tracks[0].title == "稻香" &&
              player.played_tracks[0].artist == "周杰伦",
          "self.music.play accepts single-string title/artist");
    call("self.music.get_status", "{}", 16);
    {
        std::string status = ReplyText(get_reply());
        Check(status.find("\"title\":\"稻香\"") != std::string::npos &&
                  status.find("\"artist\":\"周杰伦\"") != std::string::npos,
              "self.music.get_status reports title/artist");
    }

    // A non-string array element is rejected by schema validation.
    call("self.music.play", "{\"url\":[\"http://example.com/a.mp3\",42]}", 13);
    {
        std::string r = get_reply();
        Check(r.find("\"error\"") != std::string::npos && r.find("-32602") != std::string::npos,
              "self.music.play rejects a non-string array element");
    }

    call("self.music.get_status", "{}", 11);
    Check(ReplyText(get_reply()).find("\"position_ms\":1234") != std::string::npos,
          "self.music.get_status reports position");

    // volume.set_volume / adjust_volume / set_mute.
    call("self.audio_speaker.set_volume", "{\"volume\":60}", 20);
    Check(volume == 60, "self.audio_speaker.set_volume sets volume");
    call("self.audio_speaker.adjust_volume", "{\"delta\":30}", 21);
    Check(volume == 90, "self.audio_speaker.adjust_volume adjusts");
    call("self.audio_speaker.set_mute", "{\"muted\":true}", 22);
    Check(muted, "self.audio_speaker.set_mute mutes");

    // Validation: out-of-range and wrong type -> JSON-RPC error -32602.
    call("self.audio_speaker.set_volume", "{\"volume\":200}", 30);
    {
        std::string r = get_reply();
        Check(r.find("\"error\"") != std::string::npos && r.find("-32602") != std::string::npos,
              "out-of-range volume is rejected (-32602)");
    }
    call("self.audio_speaker.set_volume", "{\"volume\":\"loud\"}", 31);
    {
        std::string r = get_reply();
        Check(r.find("-32602") != std::string::npos, "wrong-type volume is rejected (-32602)");
    }
    call("self.led.set_mode", "{\"mode\":\"purple\"}", 32);
    {
        std::string r = get_reply();
        Check(r.find("-32602") != std::string::npos, "bad enum value is rejected (-32602)");
    }

    // led.set_color / set_brightness / set_mode off.
    call("self.led.set_color", "{\"color\":\"FF0000\"}", 40);
    Check(led.rgb_ == 0xFF0000, "self.led.set_color sets the color");
    call("self.led.set_brightness", "{\"brightness\":80}", 41);
    Check(led.brightness_ == 80 && led.rgb_ == 0xFF0000,
          "self.led.set_brightness keeps the color");
    call("self.led.set_mode", "{\"mode\":\"off\"}", 42);
    Check(!led.enabled_, "self.led.set_mode off disables the LED");

    // device.get_device_status (async).
    call("self.get_device_status", "{}", 50);
    if (!wait_reply(2000)) Check(false, "self.get_device_status replied");
    Check(ReplyText(get_reply()).find("\"volume\":40") != std::string::npos,
          "self.get_device_status returns the injected status");

    // timer.set_timer / list / cancel.
    call("self.timer.set_timer", "{\"duration_s\":60,\"label\":\"tea\"}", 60);
    Check(ReplyText(get_reply()).find("\"ok\":true") != std::string::npos,
          "self.timer.set_timer creates a timer");
    call("self.timer.list", "{}", 61);
    Check(ReplyText(get_reply()).find("\"label\":\"tea\"") != std::string::npos,
          "self.timer.list lists the timer");
    call("self.timer.cancel_all", "{}", 62);
    Check(ReplyText(get_reply()).find("\"cancelled\":1") != std::string::npos,
          "self.timer.cancel_all cancels");

    // unknown tool.
    call("self.nope", "{}", 70);
    Check(get_reply().find("\"error\"") != std::string::npos, "unknown tool returns an error");

    server.StopAsyncWorker();
    if (failures == 0) {
        printf("ALL MCP TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", failures);
    return 1;
}
