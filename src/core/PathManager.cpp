#include "core/PathManager.hpp"

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

#include <memory>
#include <mutex>
#include <string>

namespace lyrx::core {

namespace {

std::once_flag g_initFlag;
bool g_isPortable = false;
std::filesystem::path g_exeDir;
std::filesystem::path g_baseDataDir;

struct CoTaskMemDeleter {
    void operator()(PWSTR ptr) const noexcept {
        if (ptr != nullptr) {
            CoTaskMemFree(ptr);
        }
    }
};

std::filesystem::path QueryExecutableDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD copied = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (copied == 0) {
            return std::filesystem::current_path();
        }
        if (copied < buffer.size() - 1) {
            buffer.resize(copied);
            return std::filesystem::path(buffer).parent_path();
        }
        buffer.resize(buffer.size() * 2);
    }
}

std::filesystem::path QueryRoamingAppDataDir() {
    PWSTR rawPath = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_RoamingAppData, KF_FLAG_CREATE, nullptr, &rawPath);
    std::unique_ptr<wchar_t, CoTaskMemDeleter> guard(rawPath);
    if (SUCCEEDED(hr) && rawPath != nullptr) {
        return std::filesystem::path(rawPath) / L"Lyrx";
    }
    return g_exeDir / L"data";
}

void InitializeImpl() {
    g_exeDir = QueryExecutableDirectory();
    const auto roamingRoot = QueryRoamingAppDataDir().parent_path();
    g_baseDataDir = PathManager::ResolveBaseDataDir(g_exeDir, roamingRoot, g_isPortable);
}

} // namespace

std::filesystem::path PathManager::ResolveBaseDataDir(
    const std::filesystem::path& exeDir,
    const std::filesystem::path& appDataRoot,
    bool& outIsPortable) {
    std::error_code ec;
    const auto portableMarker = exeDir / L"portable";
    if (std::filesystem::exists(portableMarker, ec)) {
        outIsPortable = true;
        return exeDir / L"data";
    }
    outIsPortable = false;
    return appDataRoot / L"Lyrx";
}

void PathManager::Initialize() {
    std::call_once(g_initFlag, InitializeImpl);
}

bool PathManager::IsPortableMode() {
    Initialize();
    return g_isPortable;
}

const std::filesystem::path& PathManager::GetExecutableDir() {
    Initialize();
    return g_exeDir;
}

const std::filesystem::path& PathManager::GetBaseDataDir() {
    Initialize();
    return g_baseDataDir;
}

std::filesystem::path PathManager::GetConfigPath() {
    return GetBaseDataDir() / L"config.json";
}

std::filesystem::path PathManager::GetCacheDir() {
    return GetBaseDataDir() / L"cache";
}

std::filesystem::path PathManager::GetLocalLyricsDir() {
    return GetBaseDataDir() / L"local_lyrics";
}

std::filesystem::path PathManager::GetLogsDir() {
    return GetBaseDataDir() / L"logs";
}

std::filesystem::path PathManager::GetLogFilePath() {
    return GetLogsDir() / L"lyrx.log";
}

bool PathManager::EnsureDirectoriesExist() {
    Initialize();
    std::error_code ec;
    std::filesystem::create_directories(GetBaseDataDir(), ec);
    if (ec) {
        return false;
    }
    std::filesystem::create_directories(GetCacheDir(), ec);
    if (ec) {
        return false;
    }
    std::filesystem::create_directories(GetLocalLyricsDir(), ec);
    if (ec) {
        return false;
    }
    std::filesystem::create_directories(GetLogsDir(), ec);
    return !ec;
}

} // namespace lyrx::core
