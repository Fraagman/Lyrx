#include "media/MetadataSanitizer.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <regex>

namespace lyrx::media {

namespace {

std::string Trim(std::string_view sv) {
    const auto isSpace = [](unsigned char c) { return std::isspace(c) != 0; };
    std::size_t start = 0;
    while (start < sv.size() && isSpace(static_cast<unsigned char>(sv[start]))) {
        ++start;
    }
    std::size_t end = sv.size();
    while (end > start && isSpace(static_cast<unsigned char>(sv[end - 1]))) {
        --end;
    }
    return std::string(sv.substr(start, end - start));
}

std::string CollapseSpaces(std::string input) {
    std::string out;
    out.reserve(input.size());
    bool prevSpace = false;
    for (char ch : input) {
        if (std::isspace(static_cast<unsigned char>(ch)) != 0) {
            if (!prevSpace) {
                out.push_back(' ');
                prevSpace = true;
            }
        } else {
            out.push_back(ch);
            prevSpace = false;
        }
    }
    return Trim(out);
}

std::string StripTitleNoise(std::string_view raw) {
    std::string s(raw);

    // Strip common YouTube / browser suffixes after pipe or noise tags.
    static const std::regex kNoisePatterns(
        R"(\s*[\(\[]\s*(official(\s*(music\s*|lyric\s*)?(video|audio|mv|visualizer))?|(music|lyric)\s*video|visualizer|audio\s*only|lyrics?|4k|hd|hq|remastered(\s*\d{4})?|full\s*(song|audio)|explicit|clean)\s*[\)\]])",
        std::regex::icase);
    s = std::regex_replace(s, kNoisePatterns, "");

    static const std::regex kPipeSuffix(R"(\s*\|\s*[^|]+$)");
    s = std::regex_replace(s, kPipeSuffix, "");

    static const std::regex kFullSongSuffix(R"(\s+-\s+full\s+(song|audio)\b.*$)", std::regex::icase);
    s = std::regex_replace(s, kFullSongSuffix, "");

    return CollapseSpaces(std::move(s));
}

std::string StripArtistNoise(std::string_view raw) {
    std::string s(raw);

    static const std::regex kTopicSuffix(R"(\s*-\s*Topic$)", std::regex::icase);
    s = std::regex_replace(s, kTopicSuffix, "");

    static const std::regex kVevoSuffix(R"(VEVO$)", std::regex::icase);
    s = std::regex_replace(s, kVevoSuffix, "");

    return CollapseSpaces(std::move(s));
}

bool ContainsAsciiCaseInsensitive(std::string_view haystack, std::string_view needle) {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    const auto it = std::search(
        haystack.begin(), haystack.end(),
        needle.begin(), needle.end(),
        [](unsigned char a, unsigned char b) {
            return std::tolower(a) == std::tolower(b);
        });
    return it != haystack.end();
}

} // namespace

SanitizedMetadata MetadataSanitizer::Sanitize(std::string_view rawTitle, std::string_view rawArtist) {
    std::string title = StripTitleNoise(rawTitle);
    std::string artist = StripArtistNoise(rawArtist);

    // Split "Artist - Title" (or en-dash "Artist – Title") when browsers pack both into the title field.
    std::string_view matchedSep = " - ";
    std::size_t sep = title.find(matchedSep);
    if (sep == std::string::npos) {
        matchedSep = " \xE2\x80\x93 ";
        sep = title.find(matchedSep);
    }
    if (sep != std::string::npos) {
        const std::string left = Trim(std::string_view(title).substr(0, sep));
        const std::string right = Trim(std::string_view(title).substr(sep + matchedSep.size()));
        if (!left.empty() && !right.empty()) {
            const bool artistLooksEmptyOrChannel =
                artist.empty() ||
                ContainsAsciiCaseInsensitive(artist, "YouTube") ||
                ContainsAsciiCaseInsensitive(artist, "Chrome") ||
                ContainsAsciiCaseInsensitive(artist, "Edge") ||
                ContainsAsciiCaseInsensitive(artist, "Firefox") ||
                ContainsAsciiCaseInsensitive(artist, "Brave") ||
                artist == left;
            if (artistLooksEmptyOrChannel) {
                artist = StripArtistNoise(left);
                title = right;
            }
        }
    }

    SanitizedMetadata out;
    out.title = std::move(title);
    out.artist = std::move(artist);
    out.trackKey = BuildTrackKey(out.artist, out.title);
    return out;
}

std::string MetadataSanitizer::BuildTrackKey(std::string_view artist, std::string_view title) {
    auto normalize = [](std::string_view sv) {
        std::string res;
        res.reserve(sv.size());
        for (unsigned char c : sv) {
            if (c < 0x80) {
                if (std::isalnum(c) != 0) {
                    res.push_back(static_cast<char>(std::tolower(c)));
                } else if (std::isspace(c) != 0 && !res.empty() && res.back() != '_') {
                    res.push_back('_');
                }
            } else {
                res.push_back(static_cast<char>(c));
            }
        }
        while (!res.empty() && res.back() == '_') {
            res.pop_back();
        }
        return res;
    };

    const std::string normArtist = normalize(artist);
    const std::string normTitle = normalize(title);
    if (normArtist.empty()) {
        return normTitle;
    }
    return normArtist + "::" + normTitle;
}

} // namespace lyrx::media
