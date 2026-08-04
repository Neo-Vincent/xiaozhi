#ifndef XIAOZHI_CLI_LOG_H
#define XIAOZHI_CLI_LOG_H

#ifdef __ANDROID__
#include <android/log.h>
#endif

namespace xzcli {

// Runtime log verbosity. kInfo is the default; debug-level messages (e.g. the
// per-audio-frame traffic logs) are compiled in but suppressed unless enabled.
// On low-end devices like the R1, keeping the hot path out of logd matters:
// every emitted line is an IPC wakeup to the logging daemon.
enum class LogLevel {
    kError = 0,
    kWarn = 1,
    kInfo = 2,
    kDebug = 3,
};

void SetLogLevel(LogLevel level);
LogLevel GetLogLevel();
bool LogEnabled(LogLevel level);

// Writes one log line at the given level. The caller is expected to have
// checked LogEnabled() first (see the macros below). fmt is printf-style; do
// not pass untrusted data as the format string.
void LogPrint(LogLevel level, const char* fmt, ...)
#if defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

}  // namespace xzcli

// Level-gated macros: the log call (including its argument formatting) is
// skipped entirely when the level is disabled.
#define XZ_LOG_IMPL(level, ...)                                      \
    do {                                                             \
        if (::xzcli::LogEnabled((level))) {                          \
            ::xzcli::LogPrint((level), __VA_ARGS__);                 \
        }                                                            \
    } while (0)

#define XZ_LOGE(...) XZ_LOG_IMPL(::xzcli::LogLevel::kError, __VA_ARGS__)
#define XZ_LOGW(...) XZ_LOG_IMPL(::xzcli::LogLevel::kWarn, __VA_ARGS__)
#define XZ_LOGI(...) XZ_LOG_IMPL(::xzcli::LogLevel::kInfo, __VA_ARGS__)
#define XZ_LOGD(...) XZ_LOG_IMPL(::xzcli::LogLevel::kDebug, __VA_ARGS__)

#endif  // XIAOZHI_CLI_LOG_H
