#pragma once

#include <filesystem>

namespace lyrx::core {

class PathManager {
public:
    static void Initialize();

    [[nodiscard]] static bool IsPortableMode();
    [[nodiscard]] static const std::filesystem::path& GetExecutableDir();
    [[nodiscard]] static const std::filesystem::path& GetBaseDataDir();
    [[nodiscard]] static std::filesystem::path GetConfigPath();
    [[nodiscard]] static std::filesystem::path GetCacheDir();
    [[nodiscard]] static std::filesystem::path GetLocalLyricsDir();
    [[nodiscard]] static std::filesystem::path GetLogsDir();
    [[nodiscard]] static std::filesystem::path GetLogFilePath();

    static bool EnsureDirectoriesExist();

    // Pure helper for testing portable vs installed path resolution.
    [[nodiscard]] static std::filesystem::path ResolveBaseDataDir(
        const std::filesystem::path& exeDir,
        const std::filesystem::path& appDataRoot,
        bool& outIsPortable);
};

} // namespace lyrx::core
