#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct ID2D1DeviceContext;
struct IDWriteFactory;
struct IDWriteTextLayout;

namespace lyrx::render {

struct EffectiveTypographyColors {
    core::ColorRgba active{1.0f, 1.0f, 1.0f, 1.0f};
    core::ColorRgba inactive{1.0f, 1.0f, 1.0f, 0.52f};
    core::ColorRgba highlight{0.45f, 0.80f, 1.0f, 1.0f};
};

struct WordUtf16Range {
    std::uint32_t start = 0;
    std::uint32_t length = 0;
};

struct WordHitBox {
    core::RectF rect{};
    bool isRightToLeft = false;
};

class ShapedTextLayout {
public:
    ShapedTextLayout();
    ~ShapedTextLayout();

    ShapedTextLayout(const ShapedTextLayout&);
    ShapedTextLayout& operator=(const ShapedTextLayout&);
    ShapedTextLayout(ShapedTextLayout&&) noexcept;
    ShapedTextLayout& operator=(ShapedTextLayout&&) noexcept;

    [[nodiscard]] bool IsValid() const noexcept;
    [[nodiscard]] core::Vec2 GetMeasuredSize() const noexcept;
    [[nodiscard]] core::RectF GetMeasuredBounds() const noexcept;
    [[nodiscard]] std::uint32_t GetLineCount() const noexcept;
    [[nodiscard]] std::uint32_t GetUtf16Length() const noexcept;
    [[nodiscard]] IDWriteTextLayout* GetNative() const noexcept;

    [[nodiscard]] std::vector<WordHitBox> HitTestRange(
        std::uint32_t start,
        std::uint32_t length,
        core::Vec2 origin) const;

private:
    friend class TextLayoutEngine;
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

class TextLayoutEngine {
public:
    TextLayoutEngine();
    ~TextLayoutEngine();

    TextLayoutEngine(const TextLayoutEngine&) = delete;
    TextLayoutEngine& operator=(const TextLayoutEngine&) = delete;

    bool Initialize(IDWriteFactory* dwriteFactory);
    void Shutdown();
    void InvalidateDeviceResources();

    void Configure(const core::TypographySettings& typography);

    [[nodiscard]] static EffectiveTypographyColors ResolveColors(
        const core::TypographySettings& typography,
        const core::MediaTrackInfo& track);

    [[nodiscard]] ShapedTextLayout CreateLayout(
        std::string_view utf8Text,
        float maxWidth,
        float maxHeight,
        float fontSizeScale = 1.0f,
        std::optional<core::TextAlign> alignOverride = std::nullopt,
        bool singleLine = false) const;

    // Builds a layout directly from words when line.text needs guaranteed word-range alignment,
    // or locates each word sequentially inside line.text.
    [[nodiscard]] ShapedTextLayout CreateKaraokeLayout(
        const core::LyricLine& line,
        float maxWidth,
        float maxHeight,
        float fontSizeScale,
        std::vector<WordUtf16Range>& outWordRanges) const;

    // Must be called BEFORE ID2D1DeviceContext::BeginDraw() when blurred drop shadow is desired.
    void PrepareShadow(
        ID2D1DeviceContext* ctx,
        const ShapedTextLayout& layout,
        const core::ShadowSettings& shadow);

    // Draws only the directional drop shadow (used by KaraokeRenderer before multi-pass word fills).
    void DrawShadowOnly(
        ID2D1DeviceContext* ctx,
        const ShapedTextLayout& layout,
        core::Vec2 origin,
        const core::ShadowSettings& shadow,
        float opacityMultiplier = 1.0f);

    // Draws directional drop shadow (if enabled) followed by the crisp text layout.
    void DrawTextLayout(
        ID2D1DeviceContext* ctx,
        const ShapedTextLayout& layout,
        core::Vec2 origin,
        const core::ColorRgba& textColor,
        const core::ShadowSettings& shadow,
        float opacityMultiplier = 1.0f);

    [[nodiscard]] static std::wstring Utf8ToWide(std::string_view utf8);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
