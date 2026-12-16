#include "lyrics/ScriptScorer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <numeric>
#include <unordered_set>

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

std::vector<std::string> TokenizeNormalized(std::string_view text) {
    std::vector<std::string> tokens;
    std::string cur;
    for (unsigned char c : text) {
        if (c < 0x80) {
            if (std::isalnum(c) != 0) {
                cur.push_back(static_cast<char>(std::tolower(c)));
            } else if (!cur.empty()) {
                tokens.push_back(std::move(cur));
                cur.clear();
            }
        } else {
            cur.push_back(static_cast<char>(c));
        }
    }
    if (!cur.empty()) {
        tokens.push_back(std::move(cur));
    }
    return tokens;
}

std::string JoinTokens(const std::vector<std::string>& tokens) {
    std::string s;
    for (const auto& t : tokens) {
        s += t;
    }
    return s;
}

} // namespace

double ScriptScorer::ComputeFuzzyTitleSimilarity(std::string_view a, std::string_view b) {
    const auto tokA = TokenizeNormalized(a);
    const auto tokB = TokenizeNormalized(b);
    if (tokA.empty() || tokB.empty()) {
        return 0.0;
    }
    const std::string flatA = JoinTokens(tokA);
    const std::string flatB = JoinTokens(tokB);
    if (flatA == flatB) {
        return 1.0;
    }

    std::unordered_set<std::string> setA(tokA.begin(), tokA.end());
    std::unordered_set<std::string> setB(tokB.begin(), tokB.end());
    std::size_t intersection = 0;
    for (const auto& t : setA) {
        if (setB.contains(t)) {
            ++intersection;
        }
    }
    const std::size_t uni = setA.size() + setB.size() - intersection;
    const std::size_t minSet = std::min(setA.size(), setB.size());
    const double jaccard = (uni > 0) ? (static_cast<double>(intersection) / static_cast<double>(uni)) : 0.0;
    const double containment = (minSet > 0) ? (static_cast<double>(intersection) / static_cast<double>(minSet)) : 0.0;

    // Also compute normalized Levenshtein similarity on compact alphanumeric string.
    const std::size_t m = flatA.size();
    const std::size_t n = flatB.size();
    double editSim = 0.0;
    if (m > 0 && n > 0 && m <= 256 && n <= 256) {
        std::vector<std::size_t> dp(n + 1);
        std::iota(dp.begin(), dp.end(), 0);
        for (std::size_t i = 1; i <= m; ++i) {
            std::size_t prev = dp[0];
            dp[0] = i;
            for (std::size_t j = 1; j <= n; ++j) {
                const std::size_t tmp = dp[j];
                if (flatA[i - 1] == flatB[j - 1]) {
                    dp[j] = prev;
                } else {
                    dp[j] = 1 + std::min({prev, dp[j], dp[j - 1]});
                }
                prev = tmp;
            }
        }
        const std::size_t maxLen = std::max(m, n);
        editSim = 1.0 - static_cast<double>(dp[n]) / static_cast<double>(maxLen);
    }

    const bool prefixMatch = (flatA.rfind(flatB, 0) == 0 || flatB.rfind(flatA, 0) == 0);
    const bool substringHit = (flatA.find(flatB) != std::string::npos || flatB.find(flatA) != std::string::npos);
    const double tokenScore = (minSet >= 2)
                                  ? (0.70 * containment + 0.30 * jaccard)
                                  : jaccard;
    const double subBoost = prefixMatch ? 0.12 : (substringHit ? 0.08 : 0.0);
    return std::clamp(std::max(tokenScore, editSim * 0.85 + jaccard * 0.15) + subBoost, 0.0, 1.0);
}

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
    bool preferOriginalScript,
    bool preferNativeEvenIfUnsynced) {
    std::int64_t score = 0;

    // 1. Strongly penalize instrumental-only placeholders when lyrics exist.
    if (!candidate.isInstrumental) {
        score += 1'000'000'000LL;
    }

    // 2. Duration match (+/- 3s strict, or +/- 12s during fuzzy Pass 3).
    bool durationMatchStrict = true;
    bool durationMatchWide = true;
    std::int64_t durationDelta = 0;
    if (targetDurationMs > 0 && candidate.durationMs > 0) {
        durationDelta = std::abs(candidate.durationMs - targetDurationMs);
        durationMatchStrict = (durationDelta <= kDurationToleranceMs);
        durationMatchWide = (durationDelta <= kWideDurationToleranceMs);
    }

    const bool durationAcceptable = candidate.allowWideDurationTolerance ? durationMatchWide : durationMatchStrict;
    const bool isNative = IsNonLatinScript(candidate.script);
    const bool isSynced = (candidate.syncKind == core::LyricsSyncKind::WordSynced ||
                           candidate.syncKind == core::LyricsSyncKind::LineSynced);

    // 3. Synced records ALWAYS outrank plainLyrics unless user opted into "Prefer Native Script Even If Unsynced".
    if (preferNativeEvenIfUnsynced && preferOriginalScript && durationAcceptable && isNative) {
        score += 400'000'000LL;
    }

    if (isSynced) {
        score += 200'000'000LL;
    } else if (candidate.syncKind == core::LyricsSyncKind::Plain) {
        score += 100'000'000LL;
    }

    if (targetDurationMs > 0 && candidate.durationMs > 0) {
        if (durationMatchStrict) {
            score += 10'000'000LL;
        } else if (candidate.allowWideDurationTolerance && durationMatchWide) {
            score += 5'000'000LL;
        }
    } else {
        score += 4'000'000LL;
    }

    // 4. Native non-Latin script breaks ties within the same sync tier (e.g., Devanagari over Romanized).
    if (preferOriginalScript && durationAcceptable && isNative) {
        score += 1'000'000LL;
    }

    // 5. Word-synced breaks ties over line-synced within the same script tier.
    if (candidate.syncKind == core::LyricsSyncKind::WordSynced) {
        score += 200'000LL;
    }

    // 5. Fuzzy title similarity & exact metadata tie-breakers.
    score += static_cast<std::int64_t>(std::clamp(candidate.titleSimilarity, 0.0, 1.0) * 50'000.0);
    if (candidate.exactMetadataMatch) {
        score += 10'000LL;
    }
    score -= std::min<std::int64_t>(durationDelta, 9'999LL);

    return score;
}

std::vector<std::size_t> ScriptScorer::RankCandidates(
    const std::vector<CandidateScoreInput>& candidates,
    std::int64_t targetDurationMs,
    bool preferOriginalScript,
    bool preferNativeEvenIfUnsynced) {
    std::vector<std::size_t> indices(candidates.size());
    std::iota(indices.begin(), indices.end(), 0);

    std::vector<std::int64_t> scores(candidates.size());
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        scores[i] = ScoreCandidate(candidates[i], targetDurationMs, preferOriginalScript, preferNativeEvenIfUnsynced);
    }

    std::stable_sort(indices.begin(), indices.end(), [&](std::size_t a, std::size_t b) {
        return scores[a] > scores[b];
    });
    return indices;
}

} // namespace lyrx::lyrics
