#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::lyrics {

struct CachedCandidate {
    core::LyricsCandidateInfo info;
    core::LyricsDocument document;
};

struct CachedLyricsEntry {
    std::string cacheKey;
    std::string trackKey;
    std::string artist;
    std::string title;
    std::int64_t durationBucket = 0;
    std::int32_t offsetMs = 0;
    float scrollSpeedMultiplier = 1.0f;
    std::string activeCandidateId;
    std::vector<CachedCandidate> candidates;
};

class LocalCache {
public:
    explicit LocalCache(std::filesystem::path cacheDir = {});

    [[nodiscard]] static std::int64_t ComputeDurationBucket(std::int64_t durationMs) noexcept;
    [[nodiscard]] static std::string BuildCacheKey(
        std::string_view artist,
        std::string_view title,
        std::int64_t durationMs);

    [[nodiscard]] core::Result<CachedLyricsEntry> Load(
        std::string_view artist,
        std::string_view title,
        std::int64_t durationMs) const;

    core::Result<void> Save(const CachedLyricsEntry& entry);

    core::Result<void> UpdateSelectionAndOffset(
        std::string_view artist,
        std::string_view title,
        std::int64_t durationMs,
        std::optional<std::int32_t> offsetMs,
        std::optional<std::string> activeCandidateId,
        std::optional<float> scrollSpeedMultiplier = std::nullopt);

    [[nodiscard]] const std::filesystem::path& GetCacheDir() const noexcept;

private:
    [[nodiscard]] std::filesystem::path GetEntryPath(std::string_view cacheKey) const;

    std::filesystem::path cacheDir_;
};

} // namespace lyrx::lyrics
