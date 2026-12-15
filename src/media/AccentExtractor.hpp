#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace lyrx::media {

struct AccentExtractionResult {
    core::ImageBuffer thumbnail;
    bool hasAccentColor = false;
    core::ColorRgba accentColor{};
};

class AccentExtractor {
public:
    // Decodes encoded image bytes (JPEG/PNG/BMP/etc.) via WIC into BGRA8 and extracts a balanced accent color.
    [[nodiscard]] static core::Result<AccentExtractionResult> ExtractFromEncodedBytes(
        const std::uint8_t* data,
        std::size_t size,
        std::uint32_t maxDimension = 128);

    // Extracts a balanced vibrant accent color from a decoded BGRA8 pixel buffer.
    [[nodiscard]] static std::optional<core::ColorRgba> ExtractAccentColor(const core::ImageBuffer& image);
};

} // namespace lyrx::media
