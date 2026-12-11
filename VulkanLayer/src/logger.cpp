#include "logger.h"

#include <cstdio>
#include <ctime>
#include <mutex>

namespace igt {

namespace {
std::mutex g_log_mutex;
bool g_debug_enabled = false;
FILE* g_log_file = nullptr;

const char* LevelTag(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info:  return "INFO";
        case LogLevel::Warn:  return "WARN";
        case LogLevel::Error: return "ERROR";
    }
    return "INFO";
}
} // namespace

void InitLogger(bool enable_debug, const std::string& log_file_path) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_debug_enabled = enable_debug;
    if (g_log_file) {
        std::fclose(g_log_file);
        g_log_file = nullptr;
    }
    if (!log_file_path.empty()) {
        g_log_file = std::fopen(log_file_path.c_str(), "a");
    }
}

void LogMessage(LogLevel level, const char* fmt, ...) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (level == LogLevel::Debug && !g_debug_enabled) {
        return;
    }

    char msg_buf[2048];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(msg_buf, sizeof(msg_buf), fmt, args);
    va_end(args);

    std::time_t now = std::time(nullptr);
    struct tm tm_now {};
#ifdef _WIN32
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    char ts[32];
    std::strftime(ts, sizeof(ts), "%H:%M:%S", &tm_now);

    if (g_debug_enabled || level == LogLevel::Warn || level == LogLevel::Error) {
        std::fprintf(stderr, "[InGameTranslator %s %s] %s\n", ts, LevelTag(level), msg_buf);
        std::fflush(stderr);
    }
    if (g_log_file) {
        std::fprintf(g_log_file, "[InGameTranslator %s %s] %s\n", ts, LevelTag(level), msg_buf);
        std::fflush(g_log_file);
    }
}

} // namespace igt
