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

bool IsIndianLabelOrBrowserChannel(std::string_view artist) {
    static constexpr std::array<std::string_view, 17> kLabels = {
        "YouTube",
        "Chrome",
        "Edge",
        "Firefox",
        "Brave",
        "T-Series",
        "Saregama",
        "Tips",
        "Shemaroo",
        "Zee Music",
        "YRF",
        "SonyMusicIndia",
        "Sony Music India",
        "Speed Records",
        "Eros Now",
        "Ishtar Music",
        "VEVO"
    };
    for (std::string_view label : kLabels) {
        if (ContainsAsciiCaseInsensitive(artist, label)) {
            return true;
        }
    }
    return false;
}

std::string StripTitleNoise(std::string_view raw) {
    std::string s(raw);

    // Strip leading "Movie: <Name> |" prefix before stripping trailing pipe suffixes
    static const std::regex kLeadingMoviePipe(
        R"(^\s*(?:movie|film)\s*:\s*[^|]+\|\s*)",
        std::regex::icase);
    s = std::regex_replace(s, kLeadingMoviePipe, "");

    // Strip pipe suffixes (e.g. "| Shah Rukh Khan | T-Series | ...")
    static const std::regex kPipeSuffix(R"(\s*\|.*$)");
    s = std::regex_replace(s, kPipeSuffix, "");

    // Strip parenthesized / bracketed soundtrack & Bollywood/YouTube tags:
    // e.g. (From "Dil Se"), [From 'Rockstar'], (Official Video), [4K], (Jhankar), (Remastered 2023)
    static const std::regex kFromBracket(
        R"(\s*[\(\[]\s*from\s+[\"'\xE2\x80\x9C\xE2\x80\x98]?[^\)\]]+[\)\]])",
        std::regex::icase);
    s = std::regex_replace(s, kFromBracket, "");

    static const std::regex kNoiseBrackets(
        R"(\s*[\(\[]\s*(official(\s*(music\s*|lyric\s*|video\s*)?(video|audio|mv|visualizer|song))?|(music|lyric|full|video)\s*(video|song|audio)|lyrical(\s*video)?|visualizer|audio\s*only|lyrics?|with\s*lyrics|4k|hd|hq|jhankar(\s*beats?)?|remastered(\s*\d{4})?|original\s*motion\s*picture\s*soundtrack|full\s*(song|audio|video)|slowed\s*[\+&]\s*reverb|explicit|clean)[^\)\]]*[\)\]])",
        std::regex::icase);
    s = std::regex_replace(s, kNoiseBrackets, "");

    // Strip trailing or quoted unbracketed "From \"Movie\"" Bollywood tags
    static const std::regex kQuotedFrom(
        R"(\s+\bfrom\s+[\"\xE2\x80\x9C][^\"\xE2\x80\x9D]+[\"\xE2\x80\x9D])",
        std::regex::icase);
    s = std::regex_replace(s, kQuotedFrom, "");

    static const std::regex kUnbracketedFrom(
        R"(\s+-\s*from\s+[\"'\xE2\x80\x9C]?.+$|\s+from\s+[\"'\xE2\x80\x9C][^\"'\xE2\x80\x9D]+[\"'\xE2\x80\x9D]?$)",
        std::regex::icase);
    s = std::regex_replace(s, kUnbracketedFrom, "");

    static const std::regex kMoviePrefixOrSuffix(
        R"(\s*[\(\[]?\s*(movie|film)\s*:\s*[^\)\]]+[\)\]]?)",
        std::regex::icase);
    s = std::regex_replace(s, kMoviePrefixOrSuffix, "");

    static const std::regex kTrailingTags(
        R"(\s*(?:-|//)\s*(full\s*(song|audio|video(\s*song)?)|lyrical(\s*video)?|video\s*song|jhankar(\s*beats?)?|remastered(\s*\d{4})?|original\s*motion\s*picture\s*soundtrack|hd|4k)\b.*$)",
        std::regex::icase);
    s = std::regex_replace(s, kTrailingTags, "");

    static const std::regex kTrailingWords(
        R"(\s+\b(lyrical(\s+video)?|full\s+video\s+song|full\s+audio\s+song|full\s+video|video\s+song|full\s+song|jhankar(\s+beats?)?|remastered(\s+\d{4})?|original\s+motion\s+picture\s+soundtrack|hd|4k)\b\s*$)",
        std::regex::icase);
    for (int pass = 0; pass < 3; ++pass) {
        std::string next = std::regex_replace(s, kTrailingWords, "");
        if (next == s) {
            break;
        }
        s = std::move(next);
    }

    return CollapseSpaces(std::move(s));
}

std::string StripArtistNoise(std::string_view raw) {
    std::string s(raw);

    static const std::regex kTopicSuffix(R"(\s*-\s*Topic$)", std::regex::icase);
    s = std::regex_replace(s, kTopicSuffix, "");

    static const std::regex kVevoSuffix(R"(\s*(SonyMusicIndia)?VEVO$)", std::regex::icase);
    s = std::regex_replace(s, kVevoSuffix, "");

    static const std::regex kLabelNames(
        R"(\b(T-Series(\s+Apna\s+Punjab)?|Saregama(\s+Music)?|Tips\s*(Official|Music)?|Shemaroo(\s+Filmi\s+Gaane)?|Zee\s*Music(\s*Company)?|YRF|Sony\s*Music\s*India|Speed\s*Records|Eros\s*Now|Ishtar\s*Music)\b)",
        std::regex::icase);
    s = std::regex_replace(s, kLabelNames, "");

    // Clean stray punctuation left after label removal
    static const std::regex kEdgePunct(R"(^[\s,\-|/]+|[\s,\-|/]+$)");
    s = std::regex_replace(s, kEdgePunct, "");

    return CollapseSpaces(std::move(s));
}

} // namespace

std::string MetadataSanitizer::ExtractPrimaryArtist(std::string_view artist) {
    const std::string cleaned = StripArtistNoise(artist);
    if (cleaned.empty()) {
        return {};
    }

    static const std::regex kCollabDelim(
        R"(\s*(?:,|&|\bfeat\.?|\bft\.?|\bfeaturing\b|\bwith\b|\bx\b|/|\|)\s*)",
        std::regex::icase);
    std::cmatch match;
    if (std::regex_search(cleaned.c_str(), match, kCollabDelim)) {
        const std::string first = Trim(std::string_view(cleaned.data(), static_cast<std::size_t>(match.position())));
        if (!first.empty()) {
            return first;
        }
    }
    return cleaned;
}

SanitizedMetadata MetadataSanitizer::Sanitize(std::string_view rawTitle, std::string_view rawArtist) {
    std::string title = StripTitleNoise(rawTitle);
    const bool rawArtistWasLabelOrChannel = IsIndianLabelOrBrowserChannel(rawArtist);
    std::string artist = StripArtistNoise(rawArtist);

    // Split "Artist - Title" (or en-dash "Artist – Title") when browsers/labels pack both into title.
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
                rawArtistWasLabelOrChannel ||
                artist == left;
            if (artistLooksEmptyOrChannel) {
                const std::string leftClean = StripArtistNoise(left);
                if (!leftClean.empty()) {
                    artist = leftClean;
                    title = right;
                } else {
                    // Left side was a label like "T-Series - Song Title"
                    title = right;
                }
            }
        }
    }

    SanitizedMetadata out;
    out.title = std::move(title);
    out.artist = std::move(artist);
    out.primaryArtist = ExtractPrimaryArtist(out.artist);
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
