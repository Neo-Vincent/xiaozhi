#ifndef XIAOZHI_CLI_LOG_STORE_H
#define XIAOZHI_CLI_LOG_STORE_H

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

// Build-time switch for the /log web viewer (state changes + protocol traffic).
// Disabled by default: normal builds do not carry the rolling buffer, the /log
// page, or its /api/log endpoints. Enable with -DXZ_ENABLE_LOG_PAGE=ON when
// debugging the device from a browser.
#ifndef XZ_ENABLE_LOG_PAGE
#define XZ_ENABLE_LOG_PAGE 0
#endif

namespace xzcli {

// One entry in the device log viewer. `time` is the wall-clock timestamp
// ("YYYY-MM-DD HH:MM:SS.mmm") captured when the event happened.
struct LogEntry {
    int64_t seq = 0;        // monotonically increasing entry id
    std::string time;       // formatted wall-clock timestamp
    std::string category;   // "state" | "server" | "send"
    std::string message;
};

// Thread-safe in-memory rolling log. Producers (state machine, protocol
// traffic) call Add() from any thread; the HTTP /api/log endpoint drains the
// tail with Since(). Entries are dropped oldest-first once the ring is full,
// so memory is bounded (a small log view on the R1).
class LogStore {
public:
    LogStore() = default;

    LogStore(const LogStore&) = delete;
    LogStore& operator=(const LogStore&) = delete;

    // Append an entry. `message` is truncated to kMaxMessageLen.
    void Add(const std::string& category, const std::string& message);

    // Copy entries with seq > since (most recent `limit` of those) into `out`
    // and store the highest seq present (0 when empty) in `last_seq`. Thread-safe.
    void Since(int64_t since, int limit, std::vector<LogEntry>& out,
               int64_t& last_seq) const;

    // Drop all entries (web UI "清空" button).
    void Clear();

    int64_t MaxSeq() const;
    size_t Size() const;

    // Tunables.
    static constexpr int kMaxEntries = 2000;
    static constexpr size_t kMaxMessageLen = 1024;

private:
    mutable std::mutex mutex_;
    std::vector<LogEntry> entries_;
    int64_t seq_ = 0;
};

}  // namespace xzcli

#endif  // XIAOZHI_CLI_LOG_STORE_H
