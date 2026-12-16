#include "app/StartupManager.hpp"

#include "core/Logger.hpp"

#include <windows.h>

#include <string>

namespace lyrx::app {

namespace {

std::filesystem::path QueryCurrentExecutablePath() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD copied = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (copied == 0) {
            return {};
        }
        if (copied < buffer.size() - 1) {
            buffer.resize(copied);
            return std::filesystem::path(buffer);
        }
        buffer.resize(buffer.size() * 2);
    }
}

} // namespace

std::wstring StartupManager::BuildQuotedExeCommand(const std::filesystem::path& exePath) {
    if (exePath.empty()) {
        return {};
    }
    return L"\"" + exePath.wstring() + L"\"";
}

bool StartupManager::SyncStartupRegistry(bool enabled) {
    HKEY key = nullptr;
    const LONG openRes = RegCreateKeyExW(
        HKEY_CURRENT_USER,
        kRunKeyPath,
        0,
        nullptr,
        REG_OPTION_NON_VOLATILE,
        KEY_QUERY_VALUE | KEY_SET_VALUE,
        nullptr,
        &key,
        nullptr);
    if (openRes != ERROR_SUCCESS || !key) {
        core::Logger::LogHr(core::LogLevel::Warn, "Startup", "RegCreateKeyExW(Run)", openRes);
        return false;
    }

    bool ok = true;
    if (enabled) {
        const std::wstring cmd = BuildQuotedExeCommand(QueryCurrentExecutablePath());
        if (!cmd.empty()) {
            // Check existing value to avoid unnecessary registry writes.
            wchar_t existing[2048]{};
            DWORD existingSize = sizeof(existing);
            DWORD type = 0;
            const LONG qRes = RegQueryValueExW(
                key,
                kValueName,
                nullptr,
                &type,
                reinterpret_cast<LPBYTE>(existing),
                &existingSize);
            if (qRes != ERROR_SUCCESS || type != REG_SZ || cmd != existing) {
                const DWORD byteLen = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
                const LONG setRes = RegSetValueExW(
                    key,
                    kValueName,
                    0,
                    REG_SZ,
                    reinterpret_cast<const BYTE*>(cmd.c_str()),
                    byteLen);
                if (setRes != ERROR_SUCCESS) {
                    core::Logger::LogHr(core::LogLevel::Warn, "Startup", "RegSetValueExW(Lyrx)", setRes);
                    ok = false;
                } else {
                    LYRX_LOG_INFO("Startup", "Registered Windows startup Run entry");
                }
            }
        }
    } else {
        const LONG delRes = RegDeleteValueW(key, kValueName);
        if (delRes == ERROR_SUCCESS) {
            LYRX_LOG_INFO("Startup", "Removed Windows startup Run entry");
        } else if (delRes != ERROR_FILE_NOT_FOUND) {
            core::Logger::LogHr(core::LogLevel::Warn, "Startup", "RegDeleteValueW(Lyrx)", delRes);
            ok = false;
        }
    }

    RegCloseKey(key);
    return ok;
}

bool StartupManager::IsStartupEnabledInRegistry() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    const LONG res = RegQueryValueExW(key, kValueName, nullptr, &type, nullptr, &size);
    RegCloseKey(key);
    return res == ERROR_SUCCESS && type == REG_SZ && size > 2;
}

} // namespace lyrx::app
