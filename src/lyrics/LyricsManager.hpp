#pragma once

#include "core/Interfaces.hpp"

#include <filesystem>
#include <memory>

namespace lyrx::lyrics {

class LyricsManager final : public core::ILyricsEngine {
public:
    explicit LyricsManager(
        core::IAppDispatcher& dispatcher,
        std::filesystem::path localDir = {},
        std::filesystem::path cacheDir = {});
    ~LyricsManager() override;

    LyricsManager(const LyricsManager&) = delete;
    LyricsManager& operator=(const LyricsManager&) = delete;

    core::Result<void> Start(core::ILyricsObserver* observer) override;
    void Stop() override;
    void RequestLyricsAsync(
        const core::MediaTrackInfo& track,
        bool preferOriginalScript,
        bool preferNativeEvenIfUnsynced = false) override;
    void CycleAlternateAsync(const std::string& trackKey) override;
    void SetTrackOffsetMs(const std::string& trackKey, std::int32_t offsetMs) override;
    void SetTrackScrollSpeed(const std::string& trackKey, float speedMultiplier) override;
    void SaveTapSyncedLrcAsync(
        const std::string& trackKey,
        std::vector<core::LyricLine> stampedLines) override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace lyrx::lyrics
