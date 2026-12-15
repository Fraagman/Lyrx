#include "lyrics/ScriptScorer.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <numeric>

namespace lyrx::lyrics {

namespace {

// Decodes one UTF-8 code point, advancing `pos`. Returns U+FFFD on malformed sequences.
char32_t DecodeUtf8CodePoint(std::string_view text, std::size_t& pos) noexcept {
    if (pos >= text.size()) {
        return 0;
    }
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80) {
        ++pos;
        return b0;
    }

    auto isCont = [&](std::size_t idx) noexcept {
        return idx < text.size() && (static_cast<unsigned char>(text[idx]) & 0xC0U) == 0x80U;
    };

    if ((b0 & 0xE0U) == 0xC0U && isCont(pos + 1)) {
        const char32_t cp = ((b0 & 0x1FU) << 6) |
                            (static_cast<unsigned char>(text[pos + 1]) & 0x3FU);
        pos += 2;
        return (cp >= 0x80) ? cp : 0xFFFD;
    }
    if ((b0 & 0xF0U) == 0xE0U && isCont(pos + 1) && isCont(pos + 2)) {
        const char32_t cp = ((b0 & 0x0FU) << 12) |
                            ((static_cast<unsigned char>(text[pos + 1]) & 0x3FU) << 6) |
                            (static_cast<unsigned char>(text[pos + 2]) & 0x3FU);
        pos += 3;
        return (cp >= 0x800) ? cp : 0xFFFD;
    }
    if ((b0 & 0xF8U) == 0xF0U && isCont(pos + 1) && isCont(pos + 2) && isCont(pos + 3)) {
        const char32_t cp = ((b0 & 0x07U) << 18) |
                            ((static_cast<unsigned char>(text[pos + 1]) & 0x3FU) << 12) |
                            ((static_cast<unsigned char>(text[pos + 2]) & 0x3FU) << 6) |
                            (static_cast<unsigned char>(text[pos + 3]) & 0x3FU);
        pos += 4;
        return (cp >= 0x10000 && cp <= 0x10FFFF) ? cp : 0xFFFD;
    }

    ++pos;
    return 0xFFFD;
}

std::optional<core::ScriptType> ClassifyCodePoint(char32_t cp) noexcept {
    // Latin letters (ASCII + Latin-1/Ext-A/Ext-B/Ext-Additional)
    if ((cp >= 0x0041 && cp <= 0x005A) ||
        (cp >= 0x0061 && cp <= 0x007A) ||
        (cp >= 0x00C0 && cp <= 0x00D6) ||
        (cp >= 0x00D8 && cp <= 0x00F6) ||
        (cp >= 0x00F8 && cp <= 0x024F) ||
        (cp >= 0x1E00 && cp <= 0x1EFF)) {
        return core::ScriptType::Latin;
    }

    // Devanagari (+ Extended & Vedic)
    if ((cp >= 0x0900 && cp <= 0x097F) ||
        (cp >= 0xA8E0 && cp <= 0xA8FF) ||
        (cp >= 0x1CD0 && cp <= 0x1CFF)) {
        return core::ScriptType::Devanagari;
    }

    // Bengali
    if (cp >= 0x0980 && cp <= 0x09FF) {
        return core::ScriptType::Bengali;
    }

    // Gurmukhi (Punjabi)
    if (cp >= 0x0A00 && cp <= 0x0A7F) {
        return core::ScriptType::Gurmukhi;
    }

    // Tamil
    if (cp >= 0x0B80 && cp <= 0x0BFF) {
        return core::ScriptType::Tamil;
    }

    // Arabic (+ Supplement, Ext-A/B, Presentation Forms)
    if ((cp >= 0x0600 && cp <= 0x06FF) ||
        (cp >= 0x0750 && cp <= 0x077F) ||
        (cp >= 0x0870 && cp <= 0x08FF) ||
        (cp >= 0xFB50 && cp <= 0xFDFF) ||
        (cp >= 0xFE70 && cp <= 0xFEFF)) {
        return core::ScriptType::Arabic;
    }

    // Cyrillic (+ Supplement, Ext-A/B/C)
    if ((cp >= 0x0400 && cp <= 0x052F) ||
        (cp >= 0x2DE0 && cp <= 0x2DFF) ||
        (cp >= 0xA640 && cp <= 0xA69F) ||
        (cp >= 0x1C80 && cp <= 0x1C8F)) {
        return core::ScriptType::Cyrillic;
    }

    // Hangul (Jamo, Compatibility Jamo, Syllables, Jamo Ext-A/B)
    if ((cp >= 0x1100 && cp <= 0x11FF) ||
        (cp >= 0x3130 && cp <= 0x318F) ||
        (cp >= 0xA960 && cp <= 0xA97F) ||
        (cp >= 0xAC00 && cp <= 0xD7AF) ||
        (cp >= 0xD7B0 && cp <= 0xD7FF)) {
        return core::ScriptType::Hangul;
    }

    // CJK (Han Ideographs, Hiragana, Katakana, Bopomofo, Halfwidth Katakana)
    if ((cp >= 0x3040 && cp <= 0x30FF) ||
        (cp >= 0x3100 && cp <= 0x312F) ||
        (cp >= 0x31F0 && cp <= 0x31FF) ||
        (cp >= 0x3400 && cp <= 0x4DBF) ||
        (cp >= 0x4E00 && cp <= 0x9FFF) ||
        (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFF65 && cp <= 0xFF9F) ||
        (cp >= 0x20000 && cp <= 0x2CEAF)) {
        return core::ScriptType::Cjk;
    }

    return std::nullopt;
}

constexpr std::size_t kTrackedScripts = 9;

std::size_t ScriptIndex(core::ScriptType s) noexcept {
    switch (s) {
    case core::ScriptType::Latin:      return 0;
    case core::ScriptType::Devanagari: return 1;
    case core::ScriptType::Cjk:        return 2;
    case core::ScriptType::Hangul:     return 3;
    case core::ScriptType::Arabic:     return 4;
    case core::ScriptType::Cyrillic:   return 5;
    case core::ScriptType::Tamil:      return 6;
    case core::ScriptType::Bengali:    return 7;
    case core::ScriptType::Gurmukhi:   return 8;
    default:                           return 0;
    }
}

constexpr std::array<core::ScriptType, kTrackedScripts> kIndexToScript = {
    core::ScriptType::Latin,
    core::ScriptType::Devanagari,
    core::ScriptType::Cjk,
    core::ScriptType::Hangul,
    core::ScriptType::Arabic,
    core::ScriptType::Cyrillic,
    core::ScriptType::Tamil,
    core::ScriptType::Bengali,
    core::ScriptType::Gurmukhi,
};

std::int64_t SyncRank(core::LyricsSyncKind kind) noexcept {
    switch (kind) {
    case core::LyricsSyncKind::WordSynced: return 3;
    case core::LyricsSyncKind::LineSynced: return 2;
    case core::LyricsSyncKind::Plain:      return 1;
    default:                               return 0;
    }
}

} // namespace

core::ScriptType ScriptScorer::DetectScript(std::string_view text) {
    std::array<std::size_t, kTrackedScripts> counts{};
    std::size_t total = 0;

    std::size_t pos = 0;
    while (pos < text.size()) {
        const char32_t cp = DecodeUtf8CodePoint(text, pos);
        if (const auto script = ClassifyCodePoint(cp)) {
            ++counts[ScriptIndex(*script)];
            ++total;
        }
    }

    if (total == 0) {
        return core::ScriptType::Unknown;
    }

    std::size_t dominantIdx = 0;
    std::size_t significantScripts = 0;
    for (std::size_t i = 0; i < kTrackedScripts; ++i) {
        if (counts[i] > counts[dominantIdx]) {
            dominantIdx = i;
        }
        // Consider a script significant if it represents >= 20% of classified letters.
        if (counts[i] * 5 >= total) {
            ++significantScripts;
        }
    }

    if (significantScripts >= 2) {
        return core::ScriptType::Mixed;
    }
    return kIndexToScript[dominantIdx];
}

core::ScriptType ScriptScorer::DetectDocumentScript(const core::LyricsDocument& doc) {
    std::string combined;
    for (const auto& line : doc.lines) {
        if (!line.text.empty()) {
            combined.append(line.text);
            combined.push_back('\n');
        }
    }
    return DetectScript(combined);
}

bool ScriptScorer::IsNonLatinScript(core::ScriptType script) noexcept {
    switch (script) {
    case core::ScriptType::Devanagari:
    case core::ScriptType::Cjk:
    case core::ScriptType::Hangul:
    case core::ScriptType::Arabic:
    case core::ScriptType::Cyrillic:
    case core::ScriptType::Tamil:
    case core::ScriptType::Bengali:
    case core::ScriptType::Gurmukhi:
    case core::ScriptType::Mixed:
        return true;
    default:
        return false;
    }
}

std::string ScriptScorer::ScriptDisplayName(core::ScriptType script) {
    switch (script) {
    case core::ScriptType::Latin:      return "Latin";
    case core::ScriptType::Devanagari: return "Devanagari";
    case core::ScriptType::Cjk:        return "CJK";
    case core::ScriptType::Hangul:     return "Hangul";
    case core::ScriptType::Arabic:     return "Arabic";
    case core::ScriptType::Cyrillic:   return "Cyrillic";
    case core::ScriptType::Tamil:      return "Tamil";
    case core::ScriptType::Bengali:    return "Bengali";
    case core::ScriptType::Gurmukhi:   return "Gurmukhi";
    case core::ScriptType::Mixed:      return "Mixed";
    default:                           return "Original";
    }
}

std::int64_t ScriptScorer::ScoreCandidate(
    const CandidateScoreInput& candidate,
    std::int64_t targetDurationMs,
    bool preferOriginalScript) {
    std::int64_t score = 0;

    // 1. Strongly penalize instrumental-only placeholders when lyrics exist.
    if (!candidate.isInstrumental) {
        score += 100'000'000LL;
    }

    // 2. Duration tolerance (+/- 3s).
    bool durationMatch = true;
    std::int64_t durationDelta = 0;
    if (targetDurationMs > 0 && candidate.durationMs > 0) {
        durationDelta = std::abs(candidate.durationMs - targetDurationMs);
        durationMatch = (durationDelta <= kDurationToleranceMs);
        if (durationMatch) {
            score += 10'000'000LL;
        }
    } else {
        // Unknown duration is acceptable, though an explicit within-3s match beats it slightly.
        score += 5'000'000LL;
    }

    // 3. Native non-Latin script preference when duration matches within +/-3s.
    if (preferOriginalScript && durationMatch && IsNonLatinScript(candidate.script)) {
        score += 1'000'000LL;
    }

    // 4. Sync granularity: WordSynced > LineSynced > Plain.
    score += SyncRank(candidate.syncKind) * 100'000LL;

    // 5. Closer duration & exact metadata tie-breakers.
    if (candidate.exactMetadataMatch) {
        score += 10'000LL;
    }
    score -= std::min<std::int64_t>(durationDelta, 9'999LL);

    return score;
}

std::vector<std::size_t> ScriptScorer::RankCandidates(
    const std::vector<CandidateScoreInput>& candidates,
    std::int64_t targetDurationMs,
    bool preferOriginalScript) {
    std::vector<std::size_t> indices(candidates.size());
    std::iota(indices.begin(), indices.end(), 0);

    std::vector<std::int64_t> scores(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        scores[i] = ScoreCandidate(candidates[i], targetDurationMs, preferOriginalScript);
    }

    std::stable_sort(indices.begin(), indices.end(), [&](std::size_t a, std::size_t b) {
        return scores[a] > scores[b];
    });
    return indices;
}

} // namespace lyrx::lyrics
