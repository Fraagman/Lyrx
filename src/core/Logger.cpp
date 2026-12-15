#include "core/Logger.hpp"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <sstream>

namespace lyrx::core {

namespace {

std::mutex g_logMutex;
std::ofstream g_logFile;
std::atomic<LogLevel> g_minLevel{LogLevel::Info};

const char* LevelToString(LogLevel level) noexcept {
    switch (level) {
    case LogLevel::Trace: return "TRACE";
    case LogLevel::Debug: return "DEBUG";
    case LogLevel::Info:  return "INFO ";
    case LogLevel::Warn:  return "WARN ";
    case LogLevel::Error: return "ERROR";
    }
    return "INFO ";
}

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

std::string FormatTimestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        now.time_since_epoch()) %
                    1000;
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm localTm{};
    localtime_s(&localTm, &tt);

    std::ostringstream oss;
    oss << std::put_time(&localTm, "%H:%M:%S") << '.'
        << std::setw(3) << std::setfill('0') << ms.count();
    return oss.str();
}

std::string FormatWin32Error(std::int32_t hr) {
    LPWSTR buffer = nullptr;
    const DWORD len = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        static_cast<DWORD>(hr),
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<LPWSTR>(&buffer),
        0,
        nullptr);
    if (len == 0 || buffer == nullptr) {
        return {};
    }

    std::wstring wide(buffer, len);
    LocalFree(buffer);

    while (!wide.empty() && (wide.back() == L'\r' || wide.back() == L'\n')) {
        wide.pop_back();
    }

    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string utf8(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), utf8.data(), needed, nullptr, nullptr);
    return utf8;
}

} // namespace

void Logger::Initialize(const std::filesystem::path& logFilePath, LogLevel minLevel) {
    g_minLevel.store(minLevel, std::memory_order_relaxed);

    std::scoped_lock lock(g_logMutex);
    if (g_logFile.is_open()) {
        g_logFile.close();
    }
    if (!logFilePath.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(logFilePath.parent_path(), ec);
        g_logFile.open(logFilePath, std::ios::out | std::ios::app | std::ios::binary);
    }
}

void Logger::Shutdown() {
    std::scoped_lock lock(g_logMutex);
    if (g_logFile.is_open()) {
        g_logFile.flush();
        g_logFile.close();
    }
}

void Logger::SetLevel(LogLevel level) {
    g_minLevel.store(level, std::memory_order_relaxed);
}

LogLevel Logger::GetLevel() {
    return g_minLevel.load(std::memory_order_relaxed);
}

void Logger::Log(LogLevel level, std::string_view category, std::string_view message) {
    if (static_cast<std::uint8_t>(level) <
        static_cast<std::uint8_t>(g_minLevel.load(std::memory_order_relaxed))) {
        return;
    }

    const std::string line = std::format(
        "[{}] [{}] [{}] {}\n",
        FormatTimestamp(),
        LevelToString(level),
        category,
        message);

    const std::wstring wideLine = Utf8ToWide(line);

    std::scoped_lock lock(g_logMutex);
    if (!wideLine.empty()) {
        OutputDebugStringW(wideLine.c_str());
    }
    if (g_logFile.is_open()) {
        g_logFile.write(line.data(), static_cast<std::streamsize>(line.size()));
        g_logFile.flush();
    }
    if (GetStdHandle(STD_OUTPUT_HANDLE) != nullptr &&
        GetStdHandle(STD_OUTPUT_HANDLE) != INVALID_HANDLE_VALUE) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fflush(stdout);
    }
}

void Logger::LogHr(LogLevel level, std::string_view category, std::string_view action, std::int32_t hr) {
    const std::string sysMsg = FormatWin32Error(hr);
    if (sysMsg.empty()) {
        Log(level, category, std::format("{} failed (HRESULT=0x{:08X})", action, static_cast<std::uint32_t>(hr)));
    } else {
        Log(level, category, std::format("{} failed (HRESULT=0x{:08X}: {})", action, static_cast<std::uint32_t>(hr), sysMsg));
    }
}

} // namespace lyrx::core
