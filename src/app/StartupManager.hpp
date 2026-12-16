#pragma once

#include <filesystem>
#include <string>

namespace lyrx::app {

class StartupManager {
public:
    static constexpr const wchar_t* kRunKeyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    static constexpr const wchar_t* kValueName = L"Lyrx";

    [[nodiscard]] static std::wstring BuildQuotedExeCommand(const std::filesystem::path& exePath);
    static bool SyncStartupRegistry(bool enabled);
    [[nodiscard]] static bool IsStartupEnabledInRegistry();
};

} // namespace lyrx::app
