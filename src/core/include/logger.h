#pragma once

#include <cstdarg>
#include <string>

namespace igt {

enum class LogLevel {
    Debug = 0,
    Info = 1,
    Warn = 2,
    Error = 3,
};

void InitLogger(bool enable_debug, const std::string& log_file_path);
void LogMessage(LogLevel level, const char* fmt, ...);

#define IGT_LOG_DEBUG(...) ::igt::LogMessage(::igt::LogLevel::Debug, __VA_ARGS__)
#define IGT_LOG_INFO(...)  ::igt::LogMessage(::igt::LogLevel::Info,  __VA_ARGS__)
#define IGT_LOG_WARN(...)  ::igt::LogMessage(::igt::LogLevel::Warn,  __VA_ARGS__)
#define IGT_LOG_ERROR(...) ::igt::LogMessage(::igt::LogLevel::Error, __VA_ARGS__)

} // namespace igt
