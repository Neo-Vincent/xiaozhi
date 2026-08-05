// Unit test for LogStore: rolling ring buffer, since() filtering, truncation.
#include <cstdio>
#include <string>
#include <vector>

#include "log_store.h"

using namespace xzcli;

static int failures = 0;
#define CHECK(cond)                                                     \
    do {                                                                \
        if (!(cond)) {                                                  \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                 \
        } else {                                                        \
            printf("ok: %s\n", #cond);                                  \
        }                                                               \
    } while (0)

int main() {
    LogStore store;

    // Empty store.
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 10, out, last);
        CHECK(out.empty());
        CHECK(last == 0);
    }

    // Append + since() ordering and seqs.
    store.Add("state", "idle -> listening");
    store.Add("send", "{\"type\":\"listen\"}");
    store.Add("server", "{\"type\":\"stt\"}");
    CHECK(store.Size() == 3);
    CHECK(store.MaxSeq() == 3);

    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 10, out, last);
        CHECK(out.size() == 3);
        CHECK(out[0].seq == 1 && out[0].category == "state");
        CHECK(out[1].seq == 2 && out[1].category == "send");
        CHECK(out[2].seq == 3 && out[2].category == "server");
        CHECK(last == 3);
        // Timestamps are non-empty and shaped like a wall clock.
        CHECK(out[0].time.size() >= 19);
    }

    // since() filtering: only entries after the given seq.
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(1, 10, out, last);
        CHECK(out.size() == 2);
        CHECK(out[0].seq == 2);
        CHECK(last == 3);
    }

    // limit bounds the result.
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 2, out, last);
        CHECK(out.size() == 2);
        CHECK(out[0].seq == 1 && out[1].seq == 2);
    }

    // Regression: since == latest seq must return NOTHING (the caller has
    // consumed everything). The old code re-sent the whole history here, which
    // made the /log page duplicate every refresh when no new entries arrived.
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(3, 10, out, last);
        CHECK(out.empty());
        CHECK(last == 3);
    }
    // since > latest also returns nothing.
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(99, 10, out, last);
        CHECK(out.empty());
        CHECK(last == 3);
    }

    // Clear.
    store.Clear();
    CHECK(store.Size() == 0);
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 10, out, last);
        CHECK(out.empty());
    }

    // Ring-buffer cap: only the newest kMaxEntries survive.
    for (int i = 0; i < LogStore::kMaxEntries + 100; i++) {
        store.Add("state", "idle -> listening");
    }
    CHECK(store.Size() == static_cast<size_t>(LogStore::kMaxEntries));
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 10000, out, last);
        CHECK(out.size() == static_cast<size_t>(LogStore::kMaxEntries));
        // seq is not reset by Clear() (incremental web clients keep polling),
        // so the window is the newest kMaxEntries of whatever seq has reached.
        CHECK(out.back().seq == store.MaxSeq());
        CHECK(out.front().seq == store.MaxSeq() - LogStore::kMaxEntries + 1);
    }

    // Message truncation.
    store.Clear();
    store.Add("send", std::string(LogStore::kMaxMessageLen * 2, 'x'));
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 10, out, last);
        CHECK(out.size() == 1);
        CHECK(out[0].message.size() == LogStore::kMaxMessageLen);
    }

    // JSON \uXXXX escapes are decoded to UTF-8 on store (readable log page).
    store.Clear();
    store.Add("server",
              "{\"type\":\"tts\",\"text\":\"\\u5728\\u5462\\u7b11\\u6b7b\"}");
    store.Add("send",
              "{\"type\":\"listen\",\"text\":\"\\u4f60\\u597d\"}");
    // Emoji surrogate pair: \ud83d\ude42 = 🙂
    store.Add("server", "{\"emotion\":\"\\ud83d\\ude42\"}");
    // Non-JSON / incomplete escape: left verbatim, must not crash or garble.
    store.Add("server", "\\u5728 partial \\u12");
    {
        std::vector<LogEntry> out;
        int64_t last = -1;
        store.Since(0, 10, out, last);
        CHECK(out.size() == 4);
        CHECK(out[0].message.find("在呢笑死") != std::string::npos);
        CHECK(out[0].message.find("\\u") == std::string::npos);
        CHECK(out[1].message.find("你好") != std::string::npos);
        CHECK(out[2].message.find("\xF0\x9F\x99\x82") != std::string::npos);
        CHECK(out[3].message.find("在 partial \\u12") != std::string::npos);
    }

    if (failures == 0) {
        printf("PASS\n");
        return 0;
    }
    printf("%d FAILURES\n", failures);
    return 1;
}
