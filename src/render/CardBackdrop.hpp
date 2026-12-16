#pragma once

#include "core/Types.hpp"

#include <memory>

struct ID2D1DeviceContext;

namespace lyrx::render {

class CardBackdrop {
public:
    CardBackdrop();
    ~CardBackdrop();

    CardBackdrop(const CardBackdrop&) = delete;
    CardBackdrop& operator=(const CardBackdrop&) = delete;

    void InvalidateDeviceResources();
    void SetTrackContext(const core::MediaTrackInfo& track);

    // Shared pure geometry computation so CardBackdrop and D2DWindowRenderer never diverge.
    static void ComputeLayout(
        core::RectF cardBounds,
        const core::VisualSettings& settings,
        bool hasAlbumArt,
        core::RectF& outContentRect,
        core::RectF* outArtRect = nullptr) noexcept;

    // Draws card background, hairline border, and optional mini album art.
    // Returns the remaining content rect available for lyrics layout.
    [[nodiscard]] core::RectF DrawCard(
        ID2D1DeviceContext* ctx,
        core::RectF cardBounds,
        const core::VisualSettings& settings,
        const core::ColorRgba& effectiveAccentColor);

    // Draws the Editorial preset's crisp thin active-line accent bar.
    void DrawEditorialAccentBar(
        ID2D1DeviceContext* ctx,
        core::RectF activeLineBounds,
        const core::ColorRgba& accentColor,
        float opacity = 1.0f);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
