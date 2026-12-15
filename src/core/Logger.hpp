#pragma once

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>

namespace lyrx::core {

enum class LogLevel : std::uint8_t {
    Trace = 0,
    Debug,
    Info,
    Warn,
    Error
};

class Logger {
public:
    static void Initialize(const std::filesystem::path& logFilePath, LogLevel minLevel = LogLevel::Info);
    static void Shutdown();
    static void SetLevel(LogLevel level);
    [[nodiscard]] static LogLevel GetLevel();

    static void Log(LogLevel level, std::string_view category, std::string_view message);
    static void LogHr(LogLevel level, std::string_view category, std::string_view action, std::int32_t hr);

    template <typename... Args>
    static void LogFmt(LogLevel level, std::string_view category, std::format_string<Args...> fmt, Args&&... args) {
        if (static_cast<std::uint8_t>(level) < static_cast<std::uint8_t>(GetLevel())) {
            return;
        }
        Log(level, category, std::format(fmt, std::forward<Args>(args)...));
    }
};

} // namespace lyrx::core

#define LYRX_LOG_TRACE(cat, ...) ::lyrx::core::Logger::LogFmt(::lyrx::core::LogLevel::Trace, (cat), __VA_ARGS__)
#define LYRX_LOG_DEBUG(cat, ...) ::lyrx::core::Logger::LogFmt(::lyrx::core::LogLevel::Debug, (cat), __VA_ARGS__)
#define LYRX_LOG_INFO(cat, ...)  ::lyrx::core::Logger::LogFmt(::lyrx::core::LogLevel::Info,  (cat), __VA_ARGS__)
#define LYRX_LOG_WARN(cat, ...)  ::lyrx::core::Logger::LogFmt(::lyrx::core::LogLevel::Warn,  (cat), __VA_ARGS__)
#define LYRX_LOG_ERROR(cat, ...) ::lyrx::core::Logger::LogFmt(::lyrx::core::LogLevel::Error, (cat), __VA_ARGS__)
