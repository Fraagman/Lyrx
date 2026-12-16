#include "lyrics/LocalCache.hpp"

#include "core/Logger.hpp"
#include "core/PathManager.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <sstream>
#include <string>

namespace lyrx::lyrics {

namespace {

constexpr int kCacheSchemaVersion = 1;

std::string NormalizePart(std::string_view sv) {
    std::string res;
    res.reserve(sv.size());
    bool lastSpace = true;
    for (unsigned char c : sv) {
        if (c < 0x80) {
            if (std::isalnum(c) != 0) {
                res.push_back(static_cast<char>(std::tolower(c)));
                lastSpace = false;
            } else if (!lastSpace) {
                res.push_back('_');
                lastSpace = true;
            }
        } else {
            res.push_back(static_cast<char>(c));
            lastSpace = false;
        }
    }
    while (!res.empty() && res.back() == '_') {
        res.pop_back();
    }
    return res;
}

std::uint64_t Fnv1a64(std::string_view data) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : data) {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ULL;
    }
    return hash;
}

nlohmann::json SerializeDocument(const core::LyricsDocument& doc) {
    nlohmann::json linesJson = nlohmann::json::array();
    for (const auto& line : doc.lines) {
        nlohmann::json wordsJson = nlohmann::json::array();
        for (const auto& word : line.words) {
            wordsJson.push_back({
                {"text", word.text},
                {"startMs", word.startMs},
                {"endMs", word.endMs}
            });
        }
        linesJson.push_back({
            {"text", line.text},
            {"startMs", line.startMs},
            {"endMs", line.endMs},
            {"isInstrumental", line.isInstrumental},
            {"hasStanzaBreakBefore", line.hasStanzaBreakBefore},
            {"words", std::move(wordsJson)}
        });
    }

    return nlohmann::json{
        {"trackKey", doc.trackKey},
        {"syncKind", static_cast<int>(doc.syncKind)},
        {"isEstimatedScroll", doc.isEstimatedScroll},
        {"offsetMs", doc.offsetMs},
        {"durationMs", doc.durationMs},
        {"scrollSpeedMultiplier", doc.scrollSpeedMultiplier},
        {"activeCandidateId", doc.activeCandidateId},
        {"lines", std::move(linesJson)}
    };
}

core::LyricsDocument DeserializeDocument(const nlohmann::json& j) {
    core::LyricsDocument doc;
    doc.trackKey = j.value("trackKey", std::string{});
    doc.syncKind = static_cast<core::LyricsSyncKind>(j.value("syncKind", 0));
    doc.isEstimatedScroll = j.value("isEstimatedScroll", false);
    doc.offsetMs = j.value("offsetMs", 0);
    doc.durationMs = j.value("durationMs", std::int64_t{0});
    doc.scrollSpeedMultiplier = std::clamp(j.value("scrollSpeedMultiplier", 1.0f), 0.5f, 2.0f);
    doc.activeCandidateId = j.value("activeCandidateId", std::string{});

    if (j.contains("lines") && j["lines"].is_array()) {
        for (const auto& lineJson : j["lines"]) {
            if (!lineJson.is_object()) {
                continue;
            }
            core::LyricLine line;
            line.text = lineJson.value("text", std::string{});
            line.startMs = lineJson.value("startMs", std::int64_t{0});
            line.endMs = lineJson.value("endMs", std::int64_t{0});
            line.isInstrumental = lineJson.value("isInstrumental", false);
            line.hasStanzaBreakBefore = lineJson.value("hasStanzaBreakBefore", false);
            if (lineJson.contains("words") && lineJson["words"].is_array()) {
                for (const auto& wordJson : lineJson["words"]) {
                    if (!wordJson.is_object()) {
                        continue;
                    }
                    core::LyricWord word;
                    word.text = wordJson.value("text", std::string{});
                    word.startMs = wordJson.value("startMs", std::int64_t{0});
                    word.endMs = wordJson.value("endMs", std::int64_t{0});
                    line.words.push_back(std::move(word));
                }
            }
            doc.lines.push_back(std::move(line));
        }
    }
    return doc;
}

} // namespace

LocalCache::LocalCache(std::filesystem::path cacheDir)
    : cacheDir_(cacheDir.empty() ? core::PathManager::GetCacheDir() : std::move(cacheDir)) {}

const std::filesystem::path& LocalCache::GetCacheDir() const noexcept {
    return cacheDir_;
}

std::int64_t LocalCache::ComputeDurationBucket(std::int64_t durationMs) noexcept {
    if (durationMs <= 0) {
        return 0;
    }
    // 5-second buckets absorb minor metadata jitter across players.
    return (durationMs + 2500) / 5000;
}

std::string LocalCache::BuildCacheKey(
    std::string_view artist,
    std::string_view title,
    std::int64_t durationMs) {
    const std::string normArtist = NormalizePart(artist);
    const std::string normTitle = NormalizePart(title);
    const std::int64_t bucket = ComputeDurationBucket(durationMs);
    return std::format("{}|{}|{}", normArtist, normTitle, bucket);
}

std::filesystem::path LocalCache::GetEntryPath(std::string_view cacheKey) const {
    const std::uint64_t hash = Fnv1a64(cacheKey);
    return cacheDir_ / std::format("{:016x}.json", hash);
}

core::Result<CachedLyricsEntry> LocalCache::Load(
    std::string_view artist,
    std::string_view title,
    std::int64_t durationMs) const {
    const std::string key = BuildCacheKey(artist, title, durationMs);
    const std::filesystem::path path = GetEntryPath(key);

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return core::Result<CachedLyricsEntry>::Err(
            core::ErrorCode::NotFound, "Cache entry not found");
    }

    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return core::Result<CachedLyricsEntry>::Err(
            core::ErrorCode::IoFailure, "Failed to open cache file");
    }

    try {
        nlohmann::json root;
        in >> root;

        if (!root.is_object() || root.value("version", 0) != kCacheSchemaVersion) {
            return core::Result<CachedLyricsEntry>::Err(
                core::ErrorCode::ParseFailure, "Unsupported cache entry schema");
        }
        if (root.value("cacheKey", std::string{}) != key) {
            return core::Result<CachedLyricsEntry>::Err(
                core::ErrorCode::NotFound, "Cache key mismatch");
        }

        CachedLyricsEntry entry;
        entry.cacheKey = key;
        entry.trackKey = root.value("trackKey", std::string{});
        entry.artist = root.value("artist", std::string{});
        entry.title = root.value("title", std::string{});
        entry.durationBucket = root.value("durationBucket", std::int64_t{0});
        entry.offsetMs = root.value("offsetMs", std::int32_t{0});
        entry.scrollSpeedMultiplier = std::clamp(root.value("scrollSpeedMultiplier", 1.0f), 0.5f, 2.0f);
        entry.activeCandidateId = root.value("activeCandidateId", std::string{});

        if (root.contains("candidates") && root["candidates"].is_array()) {
            for (const auto& cJson : root["candidates"]) {
                if (!cJson.is_object()) {
                    continue;
                }
                CachedCandidate candidate;
                candidate.info.id = cJson.value("id", std::string{});
                candidate.info.label = cJson.value("label", std::string{});
                candidate.info.source = cJson.value("source", std::string{});
                candidate.info.syncKind = static_cast<core::LyricsSyncKind>(cJson.value("syncKind", 0));
                candidate.info.script = static_cast<core::ScriptType>(cJson.value("script", 0));
                candidate.info.durationMs = cJson.value("durationMs", std::int64_t{0});
                if (cJson.contains("document") && cJson["document"].is_object()) {
                    candidate.document = DeserializeDocument(cJson["document"]);
                }
                entry.candidates.push_back(std::move(candidate));
            }
        }

        return core::Result<CachedLyricsEntry>::Ok(std::move(entry));
    } catch (const std::exception& ex) {
        LYRX_LOG_WARN("LocalCache", "Failed to read cache '{}': {}", key, ex.what());
        return core::Result<CachedLyricsEntry>::Err(
            core::ErrorCode::ParseFailure, std::string("Cache parse error: ") + ex.what());
    }
}

core::Result<void> LocalCache::Save(const CachedLyricsEntry& entry) {
    if (entry.cacheKey.empty()) {
        return core::Result<void>::Err(core::ErrorCode::InvalidArgument, "Empty cacheKey");
    }

    std::error_code ec;
    std::filesystem::create_directories(cacheDir_, ec);
    if (ec) {
        return core::Result<void>::Err(core::ErrorCode::IoFailure, "Failed to create cache directory");
    }

    nlohmann::json candidatesJson = nlohmann::json::array();
    for (const auto& c : entry.candidates) {
        candidatesJson.push_back({
            {"id", c.info.id},
            {"label", c.info.label},
            {"source", c.info.source},
            {"syncKind", static_cast<int>(c.info.syncKind)},
            {"script", static_cast<int>(c.info.script)},
            {"durationMs", c.info.durationMs},
            {"document", SerializeDocument(c.document)}
        });
    }

    nlohmann::json root{
        {"version", kCacheSchemaVersion},
        {"cacheKey", entry.cacheKey},
        {"trackKey", entry.trackKey},
        {"artist", entry.artist},
        {"title", entry.title},
        {"durationBucket", entry.durationBucket},
        {"offsetMs", entry.offsetMs},
        {"scrollSpeedMultiplier", entry.scrollSpeedMultiplier},
        {"activeCandidateId", entry.activeCandidateId},
        {"candidates", std::move(candidatesJson)}
    };

    const std::filesystem::path targetPath = GetEntryPath(entry.cacheKey);
    std::filesystem::path tmpPath = targetPath;
    tmpPath += L".tmp";

    {
        std::ofstream out(tmpPath, std::ios::binary | std::ios::trunc);
        if (!out.is_open()) {
            return core::Result<void>::Err(core::ErrorCode::IoFailure, "Failed to open temporary cache file");
        }
        const std::string serialized = root.dump();
        out.write(serialized.data(), static_cast<std::streamsize>(serialized.size()));
        out.flush();
        if (!out.good()) {
            return core::Result<void>::Err(core::ErrorCode::IoFailure, "Failed writing temporary cache file");
        }
    }

    std::filesystem::rename(tmpPath, targetPath, ec);
    if (ec) {
        std::filesystem::remove(targetPath, ec);
        ec.clear();
        std::filesystem::rename(tmpPath, targetPath, ec);
        if (ec) {
            std::filesystem::remove(tmpPath, ec);
            return core::Result<void>::Err(core::ErrorCode::IoFailure, "Failed to commit cache file");
        }
    }

    return core::Result<void>::Ok();
}

core::Result<void> LocalCache::UpdateSelectionAndOffset(
    std::string_view artist,
    std::string_view title,
    std::int64_t durationMs,
    std::optional<std::int32_t> offsetMs,
    std::optional<std::string> activeCandidateId,
    std::optional<float> scrollSpeedMultiplier) {
    auto existing = Load(artist, title, durationMs);
    CachedLyricsEntry entry;
    if (existing.ok()) {
        entry = std::move(existing.value());
    } else {
        entry.cacheKey = BuildCacheKey(artist, title, durationMs);
        entry.artist = std::string(artist);
        entry.title = std::string(title);
        entry.durationBucket = ComputeDurationBucket(durationMs);
    }

    if (offsetMs.has_value()) {
        entry.offsetMs = *offsetMs;
    }
    if (activeCandidateId.has_value()) {
        entry.activeCandidateId = *activeCandidateId;
    }
    if (scrollSpeedMultiplier.has_value()) {
        entry.scrollSpeedMultiplier = std::clamp(*scrollSpeedMultiplier, 0.5f, 2.0f);
    }

    return Save(entry);
}

} // namespace lyrx::lyrics
