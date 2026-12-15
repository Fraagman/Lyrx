#pragma once

#include "core/Types.hpp"
#include "render/TextLayoutEngine.hpp"

#include <cstdint>
#include <memory>
#include <vector>

struct ID2D1DeviceContext;

namespace lyrx::render {

class KaraokeRenderer {
public:
    KaraokeRenderer();
    ~KaraokeRenderer();

    KaraokeRenderer(const KaraokeRenderer&) = delete;
    KaraokeRenderer& operator=(const KaraokeRenderer&) = delete;

    void InvalidateDeviceResources();

    // Must be called BEFORE ID2D1DeviceContext::BeginDraw() when SoftGlow is active.
    void PrepareWordGlow(
        ID2D1DeviceContext* ctx,
        const ShapedTextLayout& layout,
        const core::LyricLine& line,
        const std::vector<WordUtf16Range>& wordRanges,
        std::int64_t positionMs,
        const core::VisualSettings& settings,
        const EffectiveTypographyColors& colors);

    void DrawActiveLine(
        ID2D1DeviceContext* ctx,
        TextLayoutEngine& textEngine,
        const ShapedTextLayout& layout,
        const core::LyricLine& line,
        const std::vector<WordUtf16Range>& wordRanges,
        core::Vec2 origin,
        std::int64_t positionMs,
        const core::VisualSettings& settings,
        const EffectiveTypographyColors& colors,
        float opacityMultiplier = 1.0f);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
