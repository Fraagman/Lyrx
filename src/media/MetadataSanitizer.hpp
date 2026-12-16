#pragma once

#include <string>
#include <string_view>

namespace lyrx::media {

struct SanitizedMetadata {
    std::string title;
    std::string artist;
    std::string primaryArtist;
    std::string trackKey;
};

class MetadataSanitizer {
public:
    [[nodiscard]] static SanitizedMetadata Sanitize(std::string_view rawTitle, std::string_view rawArtist);
    [[nodiscard]] static std::string ExtractPrimaryArtist(std::string_view artist);
    [[nodiscard]] static std::string BuildTrackKey(std::string_view artist, std::string_view title);
};

} // namespace lyrx::media
