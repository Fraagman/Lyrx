#include "lyrics/LyricsParser.hpp"

#include "core/Logger.hpp"

#include <ryml.hpp>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::lyrics {

namespace {

std::string_view TrimSv(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string StripUtf8Bom(std::string_view sv) {
    if (sv.size() >= 3 &&
        static_cast<unsigned char>(sv[0]) == 0xEF &&
        static_cast<unsigned char>(sv[1]) == 0xBB &&
        static_cast<unsigned char>(sv[2]) == 0xBF) {
        sv.remove_prefix(3);
    }
    return std::string(sv);
}

std::vector<std::string_view> SplitLines(std::string_view text) {
    std::vector<std::string_view> out;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const std::size_t nl = text.find('\n', pos);
        if (nl == std::string_view::npos) {
            std::string_view line = text.substr(pos);
            if (!line.empty() && line.back() == '\r') {
                line.remove_suffix(1);
            }
            out.push_back(line);
            break;
        }
        std::string_view line = text.substr(pos, nl - pos);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        out.push_back(line);
        pos = nl + 1;
    }
    return out;
}

bool ParseUnsignedInt(std::string_view sv, std::int64_t& out) noexcept {
    if (sv.empty()) {
        return false;
    }
    std::int64_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || ptr != sv.data() + sv.size() || val < 0) {
        return false;
    }
    out = val;
    return true;
}

// Parses timestamps such as "01:23.45", "01:23.456", "01:23.4", "01:23:45", or "01:23".
std::optional<std::int64_t> ParseTimestampBody(std::string_view body) noexcept {
    body = TrimSv(body);
    const std::size_t colon1 = body.find(':');
    if (colon1 == std::string_view::npos || colon1 == 0) {
        return std::nullopt;
    }

    std::int64_t minutes = 0;
    if (!ParseUnsignedInt(body.substr(0, colon1), minutes)) {
        return std::nullopt;
    }

    const std::string_view rest = body.substr(colon1 + 1);
    if (rest.empty()) {
        return std::nullopt;
    }

    std::size_t fracSep = rest.find('.');
    if (fracSep == std::string_view::npos) {
        fracSep = rest.find(':');
    }

    std::int64_t seconds = 0;
    std::int64_t millis = 0;

    if (fracSep == std::string_view::npos) {
        if (!ParseUnsignedInt(rest, seconds)) {
            return std::nullopt;
        }
    } else {
        if (!ParseUnsignedInt(rest.substr(0, fracSep), seconds)) {
            return std::nullopt;
        }
        const std::string_view frac = rest.substr(fracSep + 1);
        if (frac.empty()) {
            return std::nullopt;
        }
        std::int64_t fracVal = 0;
        if (!ParseUnsignedInt(frac, fracVal)) {
            return std::nullopt;
        }
        if (frac.size() == 1) {
            millis = fracVal * 100;
        } else if (frac.size() == 2) {
            millis = fracVal * 10;
        } else if (frac.size() == 3) {
            millis = fracVal;
        } else {
            // Truncate sub-millisecond digits.
            std::int64_t scaled = 0;
            if (!ParseUnsignedInt(frac.substr(0, 3), scaled)) {
                return std::nullopt;
            }
            millis = scaled;
        }
    }

    return (minutes * 60 + seconds) * 1000 + millis;
}

bool ContainsEnhancedWordTags(std::string_view text) noexcept {
    std::size_t pos = 0;
    while ((pos = text.find('<', pos)) != std::string_view::npos) {
        const std::size_t close = text.find('>', pos + 1);
        if (close == std::string_view::npos) {
            break;
        }
        if (ParseTimestampBody(text.substr(pos + 1, close - pos - 1)).has_value()) {
            return true;
        }
        pos = close + 1;
    }
    return false;
}

bool ContainsWhitespace(std::string_view sv) noexcept {
    for (unsigned char ch : sv) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            return true;
        }
    }
    return false;
}

std::string JoinWordTexts(const std::vector<core::LyricWord>& words) {
    if (words.empty()) {
        return {};
    }
    bool anyHasWhitespace = false;
    for (const auto& w : words) {
        if (ContainsWhitespace(w.text)) {
            anyHasWhitespace = true;
            break;
        }
    }

    std::string out;
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (i > 0 && !anyHasWhitespace && words.size() > 1) {
            out.push_back(' ');
        }
        out += words[i].text;
    }
    return std::string(TrimSv(out));
}

void FinalizeLineEndTimes(std::vector<core::LyricLine>& lines, std::int64_t durationMs) {
    if (lines.empty()) {
        return;
    }

    std::stable_sort(lines.begin(), lines.end(), [](const core::LyricLine& a, const core::LyricLine& b) {
        return a.startMs < b.startMs;
    });

    for (std::size_t i = 0; i < lines.size(); ++i) {
        auto& line = lines[i];
        if (line.endMs <= line.startMs) {
            // Find the next line with a strictly later startMs (handles overlapping / duplicate starts).
            std::int64_t inferredEnd = 0;
            for (std::size_t j = i + 1; j < lines.size(); ++j) {
                if (lines[j].startMs > line.startMs) {
                    inferredEnd = lines[j].startMs;
                    break;
                }
            }
            if (inferredEnd > line.startMs) {
                line.endMs = inferredEnd;
            } else if (durationMs > line.startMs) {
                line.endMs = durationMs;
            } else {
                line.endMs = line.startMs + 5000;
            }
        }

        if (!line.words.empty()) {
            std::stable_sort(line.words.begin(), line.words.end(), [](const core::LyricWord& a, const core::LyricWord& b) {
                return a.startMs < b.startMs;
            });
            for (std::size_t w = 0; w < line.words.size(); ++w) {
                auto& word = line.words[w];
                if (word.endMs <= word.startMs) {
                    if (w + 1 < line.words.size() && line.words[w + 1].startMs > word.startMs) {
                        word.endMs = line.words[w + 1].startMs;
                    } else {
                        word.endMs = std::max(word.startMs + 1, line.endMs);
                    }
                }
            }
        }
    }
}

// --- RapidYAML helpers ---

[[noreturn]] void RymlOnErrorBasic(c4::csubstr msg, c4::yml::ErrorDataBasic const&, void*) {
    throw std::runtime_error(std::string(msg.str, msg.len));
}

[[noreturn]] void RymlOnErrorParse(c4::csubstr msg, c4::yml::ErrorDataParse const&, void*) {
    throw std::runtime_error(std::string(msg.str, msg.len));
}

[[noreturn]] void RymlOnErrorVisit(c4::csubstr msg, c4::yml::ErrorDataVisit const&, void*) {
    throw std::runtime_error(std::string(msg.str, msg.len));
}

c4::yml::Callbacks CreateThrowingRymlCallbacks() noexcept {
    c4::yml::Callbacks cb;
    cb.set_error_basic(&RymlOnErrorBasic);
    cb.set_error_parse(&RymlOnErrorParse);
    cb.set_error_visit(&RymlOnErrorVisit);
    return cb;
}

std::string NodeValToString(c4::yml::ConstNodeRef node) {
    if (!node.readable() || !node.has_val() || node.val_is_null()) {
        return {};
    }
    const c4::csubstr val = node.val();
    return std::string(val.str, val.len);
}

c4::yml::ConstNodeRef FindFirstChild(c4::yml::ConstNodeRef mapNode, std::initializer_list<const char*> keys) {
    if (!mapNode.readable() || !mapNode.is_map()) {
        return {};
    }
    for (const char* key : keys) {
        const c4::csubstr k = c4::to_csubstr(key);
        if (mapNode.has_child(k)) {
            return mapNode[k];
        }
    }
    return {};
}

std::optional<std::int64_t> ReadInt64Field(c4::yml::ConstNodeRef mapNode, std::initializer_list<const char*> keys) {
    const auto child = FindFirstChild(mapNode, keys);
    if (!child.readable() || !child.has_val() || child.val_is_null()) {
        return std::nullopt;
    }
    const c4::csubstr val = child.val();
    const std::string_view sv = TrimSv(std::string_view(val.str, val.len));
    if (sv.empty()) {
        return std::nullopt;
    }
    std::int64_t out = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), out);
    if (ec == std::errc{} && ptr == sv.data() + sv.size()) {
        return out;
    }
    double dval = 0.0;
    const auto [dptr, dec] = std::from_chars(sv.data(), sv.data() + sv.size(), dval);
    if (dec == std::errc{} && dptr == sv.data() + sv.size()) {
        return static_cast<std::int64_t>(dval);
    }
    return std::nullopt;
}

std::optional<bool> ReadBoolField(c4::yml::ConstNodeRef mapNode, std::initializer_list<const char*> keys) {
    const auto child = FindFirstChild(mapNode, keys);
    if (!child.readable() || !child.has_val() || child.val_is_null()) {
        return std::nullopt;
    }
    const std::string s = NodeValToString(child);
    if (s == "true" || s == "True" || s == "TRUE" || s == "1" || s == "yes") {
        return true;
    }
    if (s == "false" || s == "False" || s == "FALSE" || s == "0" || s == "no") {
        return false;
    }
    return std::nullopt;
}

bool ParseEnhancedWordsFromBody(
    std::string_view body,
    std::int64_t lineStartMs,
    std::vector<core::LyricWord>& outWords,
    std::optional<std::int64_t>& outExplicitLineEndMs,
    std::string& outPlainText) {
    struct Segment {
        std::int64_t startMs = 0;
        std::string text;
    };

    std::vector<Segment> segments;
    std::size_t pos = 0;
    std::string prefixText;

    while (pos < body.size()) {
        const std::size_t open = body.find('<', pos);
        if (open == std::string_view::npos) {
            if (segments.empty()) {
                prefixText.append(body.substr(pos));
            } else {
                segments.back().text.append(body.substr(pos));
            }
            break;
        }

        const std::size_t close = body.find('>', open + 1);
        if (close == std::string_view::npos) {
            if (segments.empty()) {
                prefixText.append(body.substr(pos));
            } else {
                segments.back().text.append(body.substr(pos));
            }
            break;
        }

        const auto maybeTs = ParseTimestampBody(body.substr(open + 1, close - open - 1));
        if (!maybeTs.has_value()) {
            // Not an enhanced timestamp tag; treat literally.
            const std::size_t chunkLen = close + 1 - pos;
            if (segments.empty()) {
                prefixText.append(body.substr(pos, chunkLen));
            } else {
                segments.back().text.append(body.substr(pos, chunkLen));
            }
            pos = close + 1;
            continue;
        }

        const std::string_view beforeTag = body.substr(pos, open - pos);
        if (segments.empty()) {
            prefixText.append(beforeTag);
        } else {
            segments.back().text.append(beforeTag);
        }

        segments.push_back(Segment{*maybeTs, {}});
        pos = close + 1;
    }

    if (segments.empty()) {
        return false;
    }

    if (!TrimSv(prefixText).empty()) {
        core::LyricWord prefixWord;
        prefixWord.text = prefixText;
        prefixWord.startMs = lineStartMs;
        prefixWord.endMs = segments.front().startMs > lineStartMs ? segments.front().startMs : 0;
        outWords.push_back(std::move(prefixWord));
    }

    // If the final tag has no text following it, it serves as the explicit end timestamp of the last word/line.
    if (segments.size() >= 2 && segments.back().text.empty()) {
        outExplicitLineEndMs = segments.back().startMs;
        segments.pop_back();
    }

    for (std::size_t i = 0; i < segments.size(); ++i) {
        if (segments[i].text.empty()) {
            continue;
        }
        core::LyricWord word;
        word.text = segments[i].text;
        word.startMs = segments[i].startMs;
        if (i + 1 < segments.size()) {
            word.endMs = segments[i + 1].startMs;
        } else if (outExplicitLineEndMs.has_value()) {
            word.endMs = *outExplicitLineEndMs;
        }
        outWords.push_back(std::move(word));
    }

    if (outWords.empty()) {
        return false;
    }

    std::string combined;
    for (const auto& w : outWords) {
        combined += w.text;
    }
    outPlainText = std::string(TrimSv(combined));
    return true;
}

} // namespace

core::Result<core::LyricsDocument> LyricsParser::ParseLyricsfileYaml(
    std::string_view yaml,
    std::int64_t durationMs) {
    const std::string clean = StripUtf8Bom(yaml);
    if (TrimSv(clean).empty()) {
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, "Empty lyricsfile YAML");
    }

    try {
        const c4::yml::Callbacks cb = CreateThrowingRymlCallbacks();
        ryml::Tree tree(cb);
        ryml::parse_in_arena(c4::csubstr(clean.data(), clean.size()), &tree);

        const c4::yml::ConstNodeRef root = tree.crootref();
        if (!root.readable() || !root.is_map()) {
            return core::Result<core::LyricsDocument>::Err(
                core::ErrorCode::ParseFailure, "lyricsfile YAML root is not a mapping");
        }

        const auto linesNode = FindFirstChild(root, {"lines"});
        if (!linesNode.readable() || !linesNode.is_seq()) {
            return core::Result<core::LyricsDocument>::Err(
                core::ErrorCode::ParseFailure, "lyricsfile YAML missing 'lines' sequence");
        }

        const bool declaredWordSync = ReadBoolField(root, {"hasWordSync", "has_word_sync"}).value_or(false);

        core::LyricsDocument doc;
        bool anyWordsFound = false;

        for (const auto& lineNode : linesNode.children()) {
            if (!lineNode.is_map()) {
                continue;
            }

            core::LyricLine line;
            line.startMs = ReadInt64Field(lineNode, {"start_ms", "startMs", "start", "startTimeMs"}).value_or(0);
            line.endMs = ReadInt64Field(lineNode, {"end_ms", "endMs", "end", "endTimeMs"}).value_or(0);
            line.isInstrumental = ReadBoolField(lineNode, {"is_instrumental", "isInstrumental", "instrumental"}).value_or(false);

            const auto textNode = FindFirstChild(lineNode, {"text", "line"});
            if (textNode.readable()) {
                line.text = std::string(TrimSv(NodeValToString(textNode)));
            }

            const auto wordsNode = FindFirstChild(lineNode, {"words"});
            if (wordsNode.readable() && wordsNode.is_seq()) {
                for (const auto& wordNode : wordsNode.children()) {
                    if (!wordNode.is_map()) {
                        continue;
                    }
                    const auto wTextNode = FindFirstChild(wordNode, {"text", "word"});
                    if (!wTextNode.readable()) {
                        continue;
                    }
                    core::LyricWord word;
                    word.text = NodeValToString(wTextNode);
                    word.startMs = ReadInt64Field(wordNode, {"start_ms", "startMs", "start", "startTimeMs"}).value_or(line.startMs);
                    word.endMs = ReadInt64Field(wordNode, {"end_ms", "endMs", "end", "endTimeMs"}).value_or(0);
                    if (!word.text.empty()) {
                        line.words.push_back(std::move(word));
                    }
                }
            }

            if (!line.words.empty()) {
                anyWordsFound = true;
                if (line.text.empty()) {
                    line.text = JoinWordTexts(line.words);
                }
                if (line.startMs == 0 && line.words.front().startMs > 0) {
                    line.startMs = line.words.front().startMs;
                }
                if (line.endMs <= line.startMs) {
                    std::int64_t maxWordEnd = 0;
                    for (const auto& w : line.words) {
                        maxWordEnd = std::max(maxWordEnd, w.endMs);
                    }
                    if (maxWordEnd > line.startMs) {
                        line.endMs = maxWordEnd;
                    }
                }
            }

            if (line.text.empty() && line.words.empty() && !line.isInstrumental) {
                continue;
            }
            doc.lines.push_back(std::move(line));
        }

        if (doc.lines.empty()) {
            return core::Result<core::LyricsDocument>::Err(
                core::ErrorCode::ParseFailure, "lyricsfile YAML contains no lyric lines");
        }

        FinalizeLineEndTimes(doc.lines, durationMs);
        doc.durationMs = durationMs;
        doc.syncKind = (anyWordsFound || declaredWordSync)
            ? (anyWordsFound ? core::LyricsSyncKind::WordSynced : core::LyricsSyncKind::LineSynced)
            : core::LyricsSyncKind::LineSynced;
        doc.isEstimatedScroll = false;
        return core::Result<core::LyricsDocument>::Ok(std::move(doc));
    } catch (const std::exception& ex) {
        LYRX_LOG_DEBUG("LyricsParser", "YAML parse failed: {}", ex.what());
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, std::string("lyricsfile YAML parse error: ") + ex.what());
    }
}

core::Result<core::LyricsDocument> LyricsParser::ParseLrc(
    std::string_view lrc,
    std::int64_t durationMs) {
    const std::string clean = StripUtf8Bom(lrc);
    if (TrimSv(clean).empty()) {
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, "Empty LRC payload");
    }

    core::LyricsDocument doc;
    bool anyWordSynced = false;
    std::int32_t lrcOffsetMs = 0;

    for (std::string_view rawLine : SplitLines(clean)) {
        std::string_view line = TrimSv(rawLine);
        if (line.empty()) {
            continue;
        }

        // Parse leading [mm:ss.xx] tags on this line.
        std::vector<std::int64_t> lineTimestamps;
        std::size_t cursor = 0;
        bool isMetadataTag = false;

        while (cursor < line.size() && line[cursor] == '[') {
            const std::size_t close = line.find(']', cursor + 1);
            if (close == std::string_view::npos) {
                break;
            }
            const std::string_view tagBody = line.substr(cursor + 1, close - cursor - 1);
            if (const auto ts = ParseTimestampBody(tagBody)) {
                lineTimestamps.push_back(*ts);
                cursor = close + 1;
                continue;
            }

            // Check for [offset:+/-N] or metadata tags like [ar:...], [ti:...], [al:...], [by:...].
            const std::size_t colon = tagBody.find(':');
            if (colon != std::string_view::npos && lineTimestamps.empty()) {
                const std::string_view key = TrimSv(tagBody.substr(0, colon));
                const std::string_view val = TrimSv(tagBody.substr(colon + 1));
                if (key == "offset" || key == "OFFSET") {
                    std::int64_t parsedOffset = 0;
                    const auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), parsedOffset);
                    if (ec == std::errc{} && ptr == val.data() + val.size()) {
                        lrcOffsetMs = static_cast<std::int32_t>(parsedOffset);
                    }
                }
                isMetadataTag = true;
            }
            break;
        }

        if (lineTimestamps.empty()) {
            (void)isMetadataTag;
            continue;
        }

        std::string_view body = line.substr(cursor);
        if (!body.empty() && body.front() == ' ') {
            // Trim single separator space after [mm:ss.xx] while preserving enhanced tags.
            std::string_view trimmedLeading = body;
            while (!trimmedLeading.empty() && (trimmedLeading.front() == ' ' || trimmedLeading.front() == '\t')) {
                trimmedLeading.remove_prefix(1);
            }
            body = trimmedLeading;
        }

        const bool hasEnhanced = ContainsEnhancedWordTags(body);
        for (std::int64_t ts : lineTimestamps) {
            core::LyricLine lyricLine;
            lyricLine.startMs = std::max<std::int64_t>(0, ts);

            if (hasEnhanced) {
                std::optional<std::int64_t> explicitEnd;
                std::string plainText;
                if (ParseEnhancedWordsFromBody(body, lyricLine.startMs, lyricLine.words, explicitEnd, plainText)) {
                    lyricLine.text = std::move(plainText);
                    if (explicitEnd.has_value() && *explicitEnd > lyricLine.startMs) {
                        lyricLine.endMs = *explicitEnd;
                    }
                    anyWordSynced = true;
                } else {
                    lyricLine.text = std::string(TrimSv(body));
                }
            } else {
                lyricLine.text = std::string(TrimSv(body));
            }

            if (lyricLine.text.empty() && lyricLine.words.empty()) {
                lyricLine.isInstrumental = true;
            }
            doc.lines.push_back(std::move(lyricLine));
        }
    }

    if (doc.lines.empty()) {
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, "No timestamped lines found in LRC");
    }

    FinalizeLineEndTimes(doc.lines, durationMs);
    doc.durationMs = durationMs;
    doc.syncKind = anyWordSynced ? core::LyricsSyncKind::WordSynced : core::LyricsSyncKind::LineSynced;
    doc.isEstimatedScroll = false;
    doc.offsetMs = lrcOffsetMs;
    return core::Result<core::LyricsDocument>::Ok(std::move(doc));
}

void LyricsParser::ApplyWeightedPlainSchedule(
    std::vector<core::LyricLine>& lines,
    std::int64_t durationMs,
    double introRatio,
    double outroRatio) {
    if (lines.empty()) {
        return;
    }

    const double safeIntro = std::clamp(introRatio, 0.0, 0.30);
    const double safeOutro = std::clamp(outroRatio, 0.0, 0.30);
    const std::int64_t effectiveDurMs = (durationMs > 0)
        ? durationMs
        : std::max<std::int64_t>(45000, static_cast<std::int64_t>(lines.size()) * 4200);

    const double totalDurD = static_cast<double>(effectiveDurMs);
    const double introMs = totalDurD * safeIntro;
    const double outroMs = totalDurD * safeOutro;
    const double vocalWindowMs = std::max(1000.0, totalDurD - introMs - outroMs);

    // Extra pause weight (~8-12s scaled to track length) for blank stanza breaks.
    const double rawPauseMs = std::clamp(totalDurD * 0.045, 8000.0, 12000.0);
    std::size_t breakCount = 0;
    for (std::size_t i = 1; i < lines.size(); ++i) {
        if (lines[i].hasStanzaBreakBefore) {
            ++breakCount;
        }
    }

    const double maxPauseBudgetMs = vocalWindowMs * 0.45;
    const double totalPauseMs = static_cast<double>(breakCount) * rawPauseMs;
    const double perBreakPauseMs = (breakCount > 0 && totalPauseMs > maxPauseBudgetMs)
        ? (maxPauseBudgetMs / static_cast<double>(breakCount))
        : rawPauseMs;
    const double activePauseSumMs = static_cast<double>(breakCount) * perBreakPauseMs;
    const double linesBudgetMs = std::max(500.0, vocalWindowMs - activePauseSumMs);

    auto countNonWhitespace = [](std::string_view sv) -> double {
        std::size_t n = 0;
        for (unsigned char ch : sv) {
            if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
                ++n;
            }
        }
        return std::max(4.0, static_cast<double>(n));
    };

    double totalWeight = 0.0;
    std::vector<double> weights(lines.size(), 4.0);
    for (std::size_t i = 0; i < lines.size(); ++i) {
        weights[i] = countNonWhitespace(lines[i].text);
        totalWeight += weights[i];
    }
    if (totalWeight <= 0.0) {
        totalWeight = static_cast<double>(lines.size());
    }

    double cursorMs = introMs;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i > 0 && lines[i].hasStanzaBreakBefore) {
            cursorMs += perBreakPauseMs;
        }
        const double lineMs = (weights[i] / totalWeight) * linesBudgetMs;
        lines[i].startMs = static_cast<std::int64_t>(std::llround(cursorMs));
        cursorMs += lineMs;
        lines[i].endMs = std::max(lines[i].startMs + 200, static_cast<std::int64_t>(std::llround(cursorMs)));
    }
}

std::string LyricsParser::FormatLrc(
    const std::vector<core::LyricLine>& stampedLines,
    std::string_view title,
    std::string_view artist) {
    std::string out;
    if (!title.empty()) {
        out += std::format("[ti:{}]\n", title);
    }
    if (!artist.empty()) {
        out += std::format("[ar:{}]\n", artist);
    }
    out += "[by:Lyrx Tap-to-Sync]\n";

    for (const auto& line : stampedLines) {
        if (line.text.empty()) {
            continue;
        }
        const std::int64_t ms = std::max<std::int64_t>(0, line.startMs);
        const std::int64_t totalCs = (ms + 5) / 10;
        const std::int64_t cs = totalCs % 100;
        const std::int64_t totalSec = totalCs / 100;
        const std::int64_t mins = totalSec / 60;
        const std::int64_t secs = totalSec % 60;
        out += std::format("[{:02}:{:02}.{:02}] {}\n", mins, secs, cs, line.text);
    }
    return out;
}

core::Result<core::LyricsDocument> LyricsParser::ParsePlainText(
    std::string_view plainText,
    std::int64_t durationMs) {
    const std::string clean = StripUtf8Bom(plainText);
    if (TrimSv(clean).empty()) {
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, "Empty plain-text lyrics");
    }

    std::vector<core::LyricLine> lines;
    bool sawBlankSinceLastLine = false;
    for (std::string_view sv : SplitLines(clean)) {
        const std::string_view trimmed = TrimSv(sv);
        if (trimmed.empty()) {
            if (!lines.empty()) {
                sawBlankSinceLastLine = true;
            }
            continue;
        }
        core::LyricLine line;
        line.text = std::string(trimmed);
        line.hasStanzaBreakBefore = sawBlankSinceLastLine;
        sawBlankSinceLastLine = false;
        lines.push_back(std::move(line));
    }

    if (lines.empty()) {
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, "No non-empty lines in plain-text lyrics");
    }

    core::LyricsDocument doc;
    doc.syncKind = core::LyricsSyncKind::Plain;
    doc.isEstimatedScroll = true;
    doc.durationMs = (durationMs > 0)
        ? durationMs
        : std::max<std::int64_t>(45000, static_cast<std::int64_t>(lines.size()) * 4200);
    doc.lines = std::move(lines);
    ApplyWeightedPlainSchedule(doc.lines, doc.durationMs);

    return core::Result<core::LyricsDocument>::Ok(std::move(doc));
}

core::Result<core::LyricsDocument> LyricsParser::ParseBest(
    std::string_view lyricsfileYaml,
    std::string_view syncedLrc,
    std::string_view plainText,
    std::int64_t durationMs) {
    if (!TrimSv(lyricsfileYaml).empty()) {
        auto res = ParseLyricsfileYaml(lyricsfileYaml, durationMs);
        if (res.ok()) {
            return res;
        }
    }

    if (!TrimSv(syncedLrc).empty()) {
        auto res = ParseLrc(syncedLrc, durationMs);
        if (res.ok()) {
            return res;
        }
    }

    if (!TrimSv(plainText).empty()) {
        auto res = ParsePlainText(plainText, durationMs);
        if (res.ok()) {
            return res;
        }
    }

    return core::Result<core::LyricsDocument>::Err(
        core::ErrorCode::NotFound, "No parseable lyrics payload found");
}

core::Result<core::LyricsDocument> LyricsParser::ParseAuto(
    std::string_view content,
    std::int64_t durationMs) {
    const std::string_view trimmed = TrimSv(content);
    if (trimmed.empty()) {
        return core::Result<core::LyricsDocument>::Err(
            core::ErrorCode::ParseFailure, "Empty lyrics content");
    }

    if (trimmed.find("lines:") != std::string_view::npos) {
        auto yamlRes = ParseLyricsfileYaml(trimmed, durationMs);
        if (yamlRes.ok()) {
            return yamlRes;
        }
    }

    auto lrcRes = ParseLrc(trimmed, durationMs);
    if (lrcRes.ok()) {
        return lrcRes;
    }

    return ParsePlainText(trimmed, durationMs);
}

} // namespace lyrx::lyrics
