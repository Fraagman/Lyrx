#include "lyrics/LocalLyricsLoader.hpp"

#include "core/Logger.hpp"
#include "core/PathManager.hpp"
#include "lyrics/LyricsParser.hpp"
#include "lyrics/ScriptScorer.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::lyrics {

namespace {

enum class LocalFormatPriority : int {
    LyricsfileYaml = 0,
    Lrc = 1,
    Text = 2,
    Unsupported = 99
};

std::string ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        const auto uch = static_cast<unsigned char>(ch);
        if (uch < 0x80) {
            ch = static_cast<char>(std::tolower(uch));
        }
    }
    return out;
}

bool EndsWithInsensitive(std::string_view str, std::string_view suffix) {
    if (str.size() < suffix.size()) {
        return false;
    }
    return ToLowerAscii(str.substr(str.size() - suffix.size())) == ToLowerAscii(suffix);
}

std::string NormalizeMatchKey(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    bool lastWasSpace = true;

    for (unsigned char ch : sv) {
        if (ch < 0x80) {
            if (std::isalnum(ch) != 0) {
                out.push_back(static_cast<char>(std::tolower(ch)));
                lastWasSpace = false;
            } else if (!lastWasSpace) {
                out.push_back(' ');
                lastWasSpace = true;
            }
        } else {
            out.push_back(static_cast<char>(ch));
            lastWasSpace = false;
        }
    }

    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    return out;
}

std::string PathToUtf8(const std::filesystem::path& p) {
    const auto u8 = p.u8string();
    return std::string(reinterpret_cast<const char*>(u8.data()), u8.size());
}

std::optional<std::string> ReadFileUtf8(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return std::nullopt;
    }
    std::ostringstream oss;
    oss << in.rdbuf();
    return oss.str();
}

struct ClassifiedLocalFile {
    std::filesystem::path path;
    std::string filenameUtf8;
    std::string normalizedStem;
    LocalFormatPriority formatPriority = LocalFormatPriority::Unsupported;
    int nameMatchRank = 99; // 0 = Artist - Title, 1 = Title only
};

} // namespace

LocalLyricsLoader::LocalLyricsLoader(std::filesystem::path localDir)
    : localDir_(localDir.empty() ? core::PathManager::GetLocalLyricsDir() : std::move(localDir)) {}

const std::filesystem::path& LocalLyricsLoader::GetLocalDir() const noexcept {
    return localDir_;
}

core::Result<LocalLoadResult> LocalLyricsLoader::LoadForTrack(const core::MediaTrackInfo& track) const {
    if (track.title.empty()) {
        return core::Result<LocalLoadResult>::Err(
            core::ErrorCode::InvalidArgument, "Track title is empty");
    }

    std::error_code ec;
    if (!std::filesystem::exists(localDir_, ec) || !std::filesystem::is_directory(localDir_, ec)) {
        return core::Result<LocalLoadResult>::Err(
            core::ErrorCode::NotFound, "Local lyrics directory does not exist");
    }

    const std::string normTitle = NormalizeMatchKey(track.title);
    const std::string normArtistTitle = track.artist.empty()
        ? std::string{}
        : NormalizeMatchKey(track.artist + " - " + track.title);

    if (normTitle.empty()) {
        return core::Result<LocalLoadResult>::Err(
            core::ErrorCode::InvalidArgument, "Normalized track title is empty");
    }

    std::vector<ClassifiedLocalFile> matches;

    for (const auto& entry : std::filesystem::directory_iterator(localDir_, ec)) {
        if (ec || !entry.is_regular_file(ec)) {
            continue;
        }
        const std::string filename = PathToUtf8(entry.path().filename());
        std::string_view stemView = filename;
        LocalFormatPriority fmt = LocalFormatPriority::Unsupported;

        if (EndsWithInsensitive(filename, ".lyricsfile.yaml")) {
            fmt = LocalFormatPriority::LyricsfileYaml;
            stemView.remove_suffix(std::string_view(".lyricsfile.yaml").size());
        } else if (EndsWithInsensitive(filename, ".lrc")) {
            fmt = LocalFormatPriority::Lrc;
            stemView.remove_suffix(std::string_view(".lrc").size());
        } else if (EndsWithInsensitive(filename, ".txt")) {
            fmt = LocalFormatPriority::Text;
            stemView.remove_suffix(std::string_view(".txt").size());
        } else {
            continue;
        }

        const std::string normStem = NormalizeMatchKey(stemView);
        if (normStem.empty()) {
            continue;
        }

        int matchRank = 99;
        if (!normArtistTitle.empty() && normStem == normArtistTitle) {
            matchRank = 0;
        } else if (normStem == normTitle) {
            matchRank = 1;
        } else {
            continue;
        }

        matches.push_back(ClassifiedLocalFile{
            entry.path(),
            filename,
            normStem,
            fmt,
            matchRank
        });
    }

    if (matches.empty()) {
        return core::Result<LocalLoadResult>::Err(
            core::ErrorCode::NotFound, "No matching local lyrics file found");
    }

    std::sort(matches.begin(), matches.end(), [](const ClassifiedLocalFile& a, const ClassifiedLocalFile& b) {
        if (a.nameMatchRank != b.nameMatchRank) {
            return a.nameMatchRank < b.nameMatchRank;
        }
        if (a.formatPriority != b.formatPriority) {
            return static_cast<int>(a.formatPriority) < static_cast<int>(b.formatPriority);
        }
        return a.filenameUtf8 < b.filenameUtf8;
    });

    LocalLoadResult result;
    for (const auto& m : matches) {
        const auto rawContent = ReadFileUtf8(m.path);
        if (!rawContent.has_value()) {
            continue;
        }

        core::Result<core::LyricsDocument> parsed = [&]() {
            switch (m.formatPriority) {
            case LocalFormatPriority::LyricsfileYaml:
                return LyricsParser::ParseLyricsfileYaml(*rawContent, track.durationMs);
            case LocalFormatPriority::Lrc:
                return LyricsParser::ParseLrc(*rawContent, track.durationMs);
            case LocalFormatPriority::Text:
                return LyricsParser::ParsePlainText(*rawContent, track.durationMs);
            default:
                return LyricsParser::ParseAuto(*rawContent, track.durationMs);
            }
        }();

        if (!parsed.ok()) {
            LYRX_LOG_WARN("LocalLyrics", "Failed to parse '{}': {}", m.filenameUtf8, parsed.error().message);
            continue;
        }

        core::LyricsDocument doc = std::move(parsed.value());
        doc.trackKey = track.trackKey;

        LocalLoadedCandidate candidate;
        candidate.filePath = m.path;
        candidate.info.id = "local:" + m.filenameUtf8;
        candidate.info.label = "Local (" + m.filenameUtf8 + ")";
        candidate.info.source = "Local";
        candidate.info.syncKind = doc.syncKind;
        candidate.info.script = ScriptScorer::DetectDocumentScript(doc);
        candidate.info.durationMs = track.durationMs;
        doc.activeCandidateId = candidate.info.id;
        candidate.document = std::move(doc);

        result.candidates.push_back(std::move(candidate));
    }

    if (result.candidates.empty()) {
        return core::Result<LocalLoadResult>::Err(
            core::ErrorCode::ParseFailure, "Matching local lyrics files failed to parse");
    }

    result.document = result.candidates.front().document;
    for (const auto& c : result.candidates) {
        result.document.alternates.push_back(c.info);
    }
    return core::Result<LocalLoadResult>::Ok(std::move(result));
}

} // namespace lyrx::lyrics
