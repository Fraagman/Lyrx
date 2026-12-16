#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::lyrics {

class LyricsParser {
public:
    static constexpr double kDefaultIntroRatio = 0.10;
    static constexpr double kDefaultOutroRatio = 0.08;
    // Parses LRCLIB `lyricsfile` YAML (supports word-level timing and overlapping vocals).
    [[nodiscard]] static core::Result<core::LyricsDocument> ParseLyricsfileYaml(
        std::string_view yaml,
        std::int64_t durationMs = 0);

    // Parses Enhanced LRC (`<mm:ss.xx>word`) or Standard LRC (`[mm:ss.xx] line`).
    [[nodiscard]] static core::Result<core::LyricsDocument> ParseLrc(
        std::string_view lrc,
        std::int64_t durationMs = 0);

    // Parses unsynced plain-text lyrics with estimated proportional scroll timing.
    [[nodiscard]] static core::Result<core::LyricsDocument> ParsePlainText(
        std::string_view plainText,
        std::int64_t durationMs = 0);

    // Selects the best available format in priority order:
    // (1) lyricsfile YAML, (2) Enhanced/Standard LRC, (3) plain text fallback.
    [[nodiscard]] static core::Result<core::LyricsDocument> ParseBest(
        std::string_view lyricsfileYaml,
        std::string_view syncedLrc,
        std::string_view plainText,
        std::int64_t durationMs = 0);

    // Auto-detects the format of a single document (YAML lyricsfile -> LRC -> plain text).
    [[nodiscard]] static core::Result<core::LyricsDocument> ParseAuto(
        std::string_view content,
        std::int64_t durationMs = 0);

    // Applies weighted vocal-window scheduling (10% intro, 8% outro, char-weighted lines, stanza pauses).
    static void ApplyWeightedPlainSchedule(
        std::vector<core::LyricLine>& lines,
        std::int64_t durationMs,
        double introRatio = kDefaultIntroRatio,
        double outroRatio = kDefaultOutroRatio);

    // Formats stamped lyric lines into a standard [mm:ss.xx] LRC file string.
    [[nodiscard]] static std::string FormatLrc(
        const std::vector<core::LyricLine>& stampedLines,
        std::string_view title = {},
        std::string_view artist = {});
};

} // namespace lyrx::lyrics
