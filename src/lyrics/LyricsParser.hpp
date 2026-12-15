#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <string_view>

namespace lyrx::lyrics {

class LyricsParser {
public:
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
};

} // namespace lyrx::lyrics
