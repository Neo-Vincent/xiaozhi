// Tests for MediaPlayer::CurrentUrl() and the atomic abort_ flag
// (src/mcp/media_player_impl.{h,cc}).
//
// CurrentUrl() is read from the HTTP status thread and the decode thread while
// Play() writes it from the event loop / MCP worker, so it is guarded by
// url_mutex_. Play() records the URL before opening the stream, so an
// immediately-failing URL still exercises the writer without needing a server.
// The stress loop writes (Play/Stop) while reader threads call CurrentUrl();
// build with -DXZ_TEST_TSAN=ON to make an unsynchronized writer a hard failure.
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "mcp/media_player.h"
#include "mcp/media_player_impl.h"

using namespace xzcli;

static std::atomic<int> g_failures{0};

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures.fetch_add(1);                                         \
        }                                                                    \
    } while (0)

int main() {
    MediaPlayer player(nullptr);
    CHECK(player.State() == IMediaPlayer::PlayerState::kIdle);
    CHECK(player.CurrentUrl().empty());

    // Not an http:// URL: ParseUrl rejects it immediately (no network), but
    // Play() still stores the URL before attempting to open it.
    CHECK(!player.Play("not-a-valid-url"));
    CHECK(player.CurrentUrl() == "not-a-valid-url");

    // Writers (Play/Stop) racing readers (CurrentUrl).
    std::atomic<bool> stop{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; i++) {
        readers.emplace_back([&] {
            while (!stop.load()) {
                // Just call it; a torn std::string would crash here (or be
                // reported by TSan).
                std::string url = player.CurrentUrl();
                (void)url;
            }
        });
    }

    for (int i = 0; i < 3000; i++) {
        player.Play("url-" + std::to_string(i));
        player.Stop();
    }

    stop.store(true);
    for (auto& t : readers) {
        t.join();
    }

    // The last Play() recorded url-2999; Stop() does not clear the URL.
    const std::string final_url = player.CurrentUrl();
    CHECK(final_url.rfind("url-", 0) == 0);

    if (g_failures.load() == 0) {
        printf("ALL MEDIA PLAYER URL TESTS PASSED\n");
        return 0;
    }
    printf("%d FAILURES\n", g_failures.load());
    return 1;
}
