#include "log.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace xzcli {

namespace {
std::atomic<int> g_log_level{static_cast<int>(LogLevel::kInfo)};
}  // namespace

void SetLogLevel(LogLevel level) {
    g_log_level.store(static_cast<int>(level));
}

LogLevel GetLogLevel() {
    return static_cast<LogLevel>(g_log_level.load());
}

bool LogEnabled(LogLevel level) {
    return static_cast<int>(level) <= g_log_level.load();
}

void LogPrint(LogLevel level, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
#ifdef __ANDROID__
    static const int kPriority[] = {ANDROID_LOG_ERROR, ANDROID_LOG_WARN,
                                    ANDROID_LOG_INFO, ANDROID_LOG_DEBUG};
    __android_log_vprint(kPriority[static_cast<int>(level)], "xzcli", fmt, args);
#else
    std::fprintf(stderr, "[xzcli] ");
    std::vfprintf(stderr, fmt, args);
    std::fprintf(stderr, "\n");
#endif
    va_end(args);
}

}  // namespace xzcli
