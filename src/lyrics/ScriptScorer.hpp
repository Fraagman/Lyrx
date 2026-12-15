#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::lyrics {

struct CandidateScoreInput {
    std::string id;
    core::LyricsSyncKind syncKind = core::LyricsSyncKind::None;
    core::ScriptType script = core::ScriptType::Unknown;
    std::int64_t durationMs = 0;
    bool exactMetadataMatch = false;
    bool isInstrumental = false;
};

class ScriptScorer {
public:
    static constexpr std::int64_t kDurationToleranceMs = 3000;

    // Detects the primary Unicode script block of a UTF-8 lyrics string.
    [[nodiscard]] static core::ScriptType DetectScript(std::string_view text);

    // Detects the combined script across all lines of a parsed LyricsDocument.
    [[nodiscard]] static core::ScriptType DetectDocumentScript(const core::LyricsDocument& doc);

    // Returns true for native non-Latin scripts (including Mixed).
    [[nodiscard]] static bool IsNonLatinScript(core::ScriptType script) noexcept;

    [[nodiscard]] static std::string ScriptDisplayName(core::ScriptType script);

    // Computes a comparable ranking score; higher is better.
    [[nodiscard]] static std::int64_t ScoreCandidate(
        const CandidateScoreInput& candidate,
        std::int64_t targetDurationMs,
        bool preferOriginalScript);

    // Returns indices into `candidates` sorted from best match to worst match.
    [[nodiscard]] static std::vector<std::size_t> RankCandidates(
        const std::vector<CandidateScoreInput>& candidates,
        std::int64_t targetDurationMs,
        bool preferOriginalScript);
};

} // namespace lyrx::lyrics
