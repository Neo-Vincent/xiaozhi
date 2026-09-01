// MCP server unit test: register music tools, exercise tools/list and
// tools/call with a mock media player via dependency injection.
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include "cJSON.h"
#include "mcp/mcp_server.h"
#include "mcp/media_player.h"
#include "mcp/tools/music_tool.h"

using namespace xzcli;

namespace {
class MockPlayer : public IMediaPlayer {
public:
    bool Play(const std::string& url) override {
        played_url = url;
        state_ = PlayerState::kPlaying;
        return true;
    }
    void Pause() override { state_ = PlayerState::kPaused; }
    void Resume() override { state_ = PlayerState::kPlaying; }
    void Stop() override { state_ = PlayerState::kIdle; }
    PlayerState State() const override { return state_; }
    std::string CurrentUrl() const override { return played_url; }
    bool Active() const override { return state_ != PlayerState::kIdle; }
    void SetStateObserver(StateObserver) override {}
    void SetTrackEndedCallback(TrackEndedCallback cb) override { ended_cb = std::move(cb); }
    void SetLevelObserver(LevelObserver) override {}
    void SetRenderReferenceCallback(RenderReferenceCallback) override {}
    PlayerState state_ = PlayerState::kIdle;
    int volume = 70;
    std::string played_url;
    TrackEndedCallback ended_cb;
};

// Parse JSON, extract id.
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
}  // namespace

int main() {
    int failures = 0;
    MockPlayer player;
    McpServer server;
    MusicTools tools(&player);
    tools.Register(server);

    // music.play / music.stop are async (they run on the McpServer worker so
    // the event loop never blocks); the test must wait for the deferred reply.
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
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            if (replied.load()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    };

    // tools/list
    {
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
        cJSON_AddStringToObject(msg, "method", "tools/list");
        cJSON_AddNumberToObject(msg, "id", 1);
        server.HandleMessage(msg);
        cJSON_Delete(msg);
        std::string r = get_reply();
        if (r.find("music.play") == std::string::npos ||
            r.find("music.stop") == std::string::npos) {
            fprintf(stderr, "FAIL: tools/list missing music tools\n%s\n", r.c_str());
            failures++;
        } else {
            printf("ok: tools/list returns music tools\n");
        }
    }

    // tools/call music.play (async: wait for the worker reply)
    {
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
        cJSON_AddStringToObject(msg, "method", "tools/call");
        cJSON* params = cJSON_CreateObject();
        cJSON_AddStringToObject(params, "name", "music.play");
        cJSON* args = cJSON_CreateObject();
        cJSON_AddStringToObject(args, "url", "http://example.com/song.mp3");
        cJSON_AddItemToObject(params, "arguments", args);
        cJSON_AddItemToObject(msg, "params", params);
        cJSON_AddNumberToObject(msg, "id", 2);
        replied = false;
        server.HandleMessage(msg);
        cJSON_Delete(msg);
        if (!wait_reply(3000)) {
            fprintf(stderr, "FAIL: async music.play produced no reply\n");
            failures++;
        }
        if (player.played_url != "http://example.com/song.mp3") {
            fprintf(stderr, "FAIL: music.play did not invoke player (url=%s)\n",
                    player.played_url.c_str());
            failures++;
        } else {
            printf("ok: music.play invoked player (url)\n");
        }
        std::string r = get_reply();
        if (r.find("result") == std::string::npos || ParseId(r) != 2) {
            fprintf(stderr, "FAIL: music.play reply missing/invalid\n%s\n", r.c_str());
            failures++;
        } else {
            printf("ok: music.play reply has result + id=2\n");
        }
    }

    // tools/call music.get_status
    {
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
        cJSON_AddStringToObject(msg, "method", "tools/call");
        cJSON* params = cJSON_CreateObject();
        cJSON_AddStringToObject(params, "name", "music.get_status");
        cJSON_AddItemToObject(params, "arguments", cJSON_CreateObject());
        cJSON_AddItemToObject(msg, "params", params);
        cJSON_AddNumberToObject(msg, "id", 3);
        replied = false;
        server.HandleMessage(msg);
        cJSON_Delete(msg);
        std::string r = get_reply();
        if (r.find("playing") == std::string::npos) {
            fprintf(stderr, "FAIL: music.get_status not playing\n%s\n", r.c_str());
            failures++;
        } else {
            printf("ok: music.get_status reports playing\n");
        }
    }

    // unknown tool -> error
    {
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "jsonrpc", "2.0");
        cJSON_AddStringToObject(msg, "method", "tools/call");
        cJSON* params = cJSON_CreateObject();
        cJSON_AddStringToObject(params, "name", "unknown.tool");
        cJSON_AddItemToObject(params, "arguments", cJSON_CreateObject());
        cJSON_AddItemToObject(msg, "params", params);
        cJSON_AddNumberToObject(msg, "id", 4);
        replied = false;
        server.HandleMessage(msg);
        cJSON_Delete(msg);
        std::string r = get_reply();
        if (r.find("error") == std::string::npos) {
            fprintf(stderr, "FAIL: unknown tool should error\n%s\n", r.c_str());
            failures++;
        } else {
            printf("ok: unknown tool returns error\n");
        }
    }

    server.StopAsyncWorker();
    if (failures == 0) {
        printf("ALL MCP TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", failures);
    return 1;
}
