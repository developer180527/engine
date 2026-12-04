#include "assetlib/log.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace assetlib {
namespace {
std::atomic<LogSink> g_sink{nullptr};

void defaultSink(LogLevel level, const char* tag, const char* message) {
    std::FILE* to = level >= LogLevel::Warning ? stderr : stdout;
    std::fprintf(to, "[%s] %s\n", tag, message);
}
}  // namespace

LogSink setLogSink(LogSink sink) {
    return g_sink.exchange(sink, std::memory_order_acq_rel);
}

void log(LogLevel level, const char* tag, const char* fmt, ...) {
    char buf[1024];
    va_list a;
    va_start(a, fmt);
    const int n = std::vsnprintf(buf, sizeof buf, fmt, a);
    va_end(a);
    if (n < 0) return;
    // One line: a trailing newline from an old printf call site is dropped.
    size_t len = (size_t)n < sizeof buf ? (size_t)n : sizeof buf - 1;
    while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
    const LogSink sink = g_sink.load(std::memory_order_acquire);
    (sink ? sink : defaultSink)(level, tag, buf);
}

}  // namespace assetlib
