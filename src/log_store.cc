#include "log_store.h"

#include <chrono>
#include <cstdio>
#include <ctime>

namespace xzcli {

namespace {

// Current wall-clock time as "YYYY-MM-DD HH:MM:SS.mmm".
std::string NowTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) %
                    1000;
    const std::time_t t = std::chrono::system_clock::to_time_t(now);
    std::tm tm;
    localtime_r(&t, &tm);
    char buf[96];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d.%03d",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
             tm.tm_min, tm.tm_sec, static_cast<int>(ms.count()));
    return buf;
}

int HexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Decode JSON \uXXXX escapes (including surrogate pairs) to UTF-8 in place.
// Non-JSON or truncated input is left untouched (incomplete escapes are copied
// verbatim). Used so the /log page shows readable Chinese/emoji instead of the
// raw \u5728... escape sequences in the wire JSON.
void DecodeJsonUnicode(std::string& s) {
    if (s.find("\\u") == std::string::npos) {
        return;
    }
    std::string out;
    out.reserve(s.size());
    const size_t n = s.size();
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\\' && i + 1 < n && s[i + 1] == 'u' && i + 6 <= n) {
            int h[4];
            bool ok = true;
            for (int k = 0; k < 4; k++) {
                h[k] = HexValue(s[i + 2 + k]);
                if (h[k] < 0) {
                    ok = false;
                    break;
                }
            }
            if (ok) {
                uint32_t cp =
                    static_cast<uint32_t>(h[0] << 12 | h[1] << 8 | h[2] << 4 | h[3]);
                size_t consumed = 6;  // "\uXXXX"
                // Surrogate pair: \uD800-\uDBFF followed by \uDC00-\uDFFF.
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 12 <= n &&
                    s[i + 6] == '\\' && s[i + 7] == 'u') {
                    int l[4];
                    bool lok = true;
                    for (int k = 0; k < 4; k++) {
                        l[k] = HexValue(s[i + 8 + k]);
                        if (l[k] < 0) {
                            lok = false;
                            break;
                        }
                    }
                    if (lok) {
                        const uint32_t lo =
                            static_cast<uint32_t>(l[0] << 12 | l[1] << 8 | l[2] << 4 | l[3]);
                        if (lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            consumed = 12;  // "\uXXXX\uXXXX"
                        }
                    }
                }
                // Encode the codepoint as UTF-8.
                if (cp < 0x80) {
                    out += static_cast<char>(cp);
                } else if (cp < 0x800) {
                    out += static_cast<char>(0xC0 | (cp >> 6));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                } else if (cp < 0x10000) {
                    out += static_cast<char>(0xE0 | (cp >> 12));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                } else {
                    out += static_cast<char>(0xF0 | (cp >> 18));
                    out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
                    out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
                    out += static_cast<char>(0x80 | (cp & 0x3F));
                }
                i += consumed - 1;
                continue;
            }
        }
        out += s[i];
    }
    s = std::move(out);
}

}  // namespace

void LogStore::Add(const std::string& category, const std::string& message) {
    std::lock_guard<std::mutex> lock(mutex_);
    LogEntry e;
    e.seq = ++seq_;
    e.time = NowTimestamp();
    e.category = category;
    std::string decoded = message;
    DecodeJsonUnicode(decoded);
    e.message = decoded.size() > kMaxMessageLen
                    ? decoded.substr(0, kMaxMessageLen)
                    : decoded;
    entries_.push_back(std::move(e));
    if (static_cast<int>(entries_.size()) > kMaxEntries) {
        entries_.erase(entries_.begin(),
                       entries_.begin() + (entries_.size() - kMaxEntries));
    }
}

void LogStore::Since(int64_t since, int limit, std::vector<LogEntry>& out,
                     int64_t& last_seq) const {
    out.clear();
    std::lock_guard<std::mutex> lock(mutex_);
    last_seq = seq_;
    if (entries_.empty()) {
        return;
    }
    // Find the first entry with seq > since. If none exists (the caller has
    // already consumed everything), return nothing instead of re-sending the
    // whole history (that would make the web UI duplicate every refresh).
    size_t first = 0;
    for (size_t i = 0; i < entries_.size(); i++) {
        if (entries_[i].seq > since) {
            first = i;
            break;
        }
        first = i + 1;
    }
    if (first >= entries_.size()) {
        return;
    }
    if (limit <= 0) {
        limit = 200;
    }
    const size_t n = std::min<size_t>(
        static_cast<size_t>(limit), entries_.size() - first);
    out.assign(entries_.begin() + first,
               entries_.begin() + first + static_cast<ptrdiff_t>(n));
}

void LogStore::Clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

int64_t LogStore::MaxSeq() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return seq_;
}

size_t LogStore::Size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

}  // namespace xzcli
