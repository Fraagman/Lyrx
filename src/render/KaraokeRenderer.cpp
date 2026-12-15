#include "render/KaraokeRenderer.hpp"

#include <windows.h>

#include <d2d1_1.h>
#include <d2d1effects.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <vector>

namespace lyrx::render {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;

D2D1_COLOR_F ToD2DColor(const core::ColorRgba& c, float opacityMult = 1.0f) {
    return D2D1::ColorF(
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f),
        std::clamp(c.a * opacityMult, 0.0f, 1.0f));
}

core::ColorRgba LerpColor(const core::ColorRgba& a, const core::ColorRgba& b, float t) {
    const float u = std::clamp(t, 0.0f, 1.0f);
    return core::ColorRgba{
        a.r + (b.r - a.r) * u,
        a.g + (b.g - a.g) * u,
        a.b + (b.b - a.b) * u,
        a.a + (b.a - a.a) * u
    };
}

core::ColorRgba ComputeFilledColor(
    const EffectiveTypographyColors& colors,
    float intensity) {
    const float blend = std::clamp(intensity, 0.0f, 1.0f);
    core::ColorRgba filled = LerpColor(colors.active, colors.highlight, 0.35f + 0.65f * blend);
    if (intensity > 1.0f) {
        const float boost = std::clamp((intensity - 1.0f) * 0.35f, 0.0f, 0.35f);
        filled.r = std::clamp(filled.r + boost, 0.0f, 1.0f);
        filled.g = std::clamp(filled.g + boost, 0.0f, 1.0f);
        filled.b = std::clamp(filled.b + boost, 0.0f, 1.0f);
    }
    filled.a = colors.active.a;
    return filled;
}

core::ColorRgba ComputeUnfilledColor(const EffectiveTypographyColors& colors) {
    core::ColorRgba unfilled = LerpColor(colors.inactive, colors.active, 0.25f);
    unfilled.a = std::max(colors.inactive.a, 0.50f);
    return unfilled;
}

float ComputeWordProgress(const core::LyricWord& word, std::int64_t positionMs) {
    if (word.endMs <= word.startMs) {
        return positionMs >= word.startMs ? 1.0f : 0.0f;
    }
    if (positionMs <= word.startMs) {
        return 0.0f;
    }
    if (positionMs >= word.endMs) {
        return 1.0f;
    }
    return static_cast<float>(positionMs - word.startMs) /
           static_cast<float>(word.endMs - word.startMs);
}

float ComputePopEnvelope(const core::LyricWord& word, std::int64_t positionMs) {
    if (positionMs < word.startMs || positionMs > word.endMs) {
        return 0.0f;
    }
    const std::int64_t dur = std::max<std::int64_t>(60, word.endMs - word.startMs);
    const float u = std::clamp(
        static_cast<float>(positionMs - word.startMs) / static_cast<float>(dur),
        0.0f,
        1.0f);
    if (u < 0.25f) {
        return std::sin((u / 0.25f) * (kPi * 0.5f));
    }
    return std::cos(((u - 0.25f) / 0.75f) * (kPi * 0.5f));
}

} // namespace

struct KaraokeRenderer::Impl {
    ComPtr<ID2D1SolidColorBrush> baseBrush;
    ComPtr<ID2D1SolidColorBrush> highlightBrush;
    ComPtr<ID2D1SolidColorBrush> transparentBrush;
    ComPtr<ID2D1Effect> gaussianBlurEffect;
    ComPtr<ID2D1CommandList> glowCommandList;
    bool glowPrepared = false;

    bool EnsureResources(ID2D1DeviceContext* ctx) {
        if (!ctx) {
            return false;
        }
        if (!baseBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
                    baseBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        if (!highlightBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(0.45f, 0.80f, 1.0f, 1.0f),
                    highlightBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        if (!transparentBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f),
                    transparentBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        if (!gaussianBlurEffect) {
            if (FAILED(ctx->CreateEffect(
                    CLSID_D2D1GaussianBlur,
                    gaussianBlurEffect.ReleaseAndGetAddressOf()))) {
                gaussianBlurEffect.Reset();
            }
        }
        return true;
    }

    void DrawColorSweep(
        ID2D1DeviceContext* ctx,
        TextLayoutEngine& textEngine,
        const ShapedTextLayout& layout,
        const core::LyricLine& line,
        const std::vector<WordUtf16Range>& wordRanges,
        core::Vec2 origin,
        std::int64_t positionMs,
        const core::VisualSettings& settings,
        const EffectiveTypographyColors& colors,
        float opacityMultiplier) {
        textEngine.DrawShadowOnly(ctx, layout, origin, settings.shadow, opacityMultiplier);

        const core::ColorRgba unfilled = ComputeUnfilledColor(colors);
        const core::ColorRgba filled = ComputeFilledColor(colors, settings.highlightIntensity);

        baseBrush->SetColor(ToD2DColor(unfilled, opacityMultiplier));
        ctx->DrawTextLayout(
            D2D1::Point2F(origin.x, origin.y),
            layout.GetNative(),
            baseBrush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        const D2D1_COLOR_F filledD2D = ToD2DColor(filled, opacityMultiplier);
        const D2D1_COLOR_F transparentD2D = D2D1::ColorF(filledD2D.r, filledD2D.g, filledD2D.b, 0.0f);
        highlightBrush->SetColor(filledD2D);

        for (std::size_t i = 0; i < line.words.size(); ++i) {
            const float progress = ComputeWordProgress(line.words[i], positionMs);
            if (progress <= 0.001f) {
                continue;
            }
            const auto& range = wordRanges[i];
            if (range.length == 0) {
                continue;
            }

            const auto boxes = layout.HitTestRange(range.start, range.length, origin);
            for (const auto& box : boxes) {
                if (box.rect.width <= 0.01f || box.rect.height <= 0.01f) {
                    continue;
                }
                const D2D1_RECT_F clipRect = D2D1::RectF(
                    box.rect.x - 1.5f,
                    box.rect.y - 4.0f,
                    box.rect.x + box.rect.width + 1.5f,
                    box.rect.y + box.rect.height + 4.0f);

                ctx->PushAxisAlignedClip(clipRect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

                if (progress >= 0.995f) {
                    ctx->DrawTextLayout(
                        D2D1::Point2F(origin.x, origin.y),
                        layout.GetNative(),
                        highlightBrush.Get(),
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                } else {
                    const float feather = 0.06f;
                    const float stop0 = std::clamp(progress - feather, 0.0f, 1.0f);
                    const float stop1 = std::clamp(progress + feather, stop0 + 0.001f, 1.0f);
                    const D2D1_GRADIENT_STOP stops[] = {
                        {0.0f, filledD2D},
                        {stop0, filledD2D},
                        {stop1, transparentD2D},
                        {1.0f, transparentD2D}
                    };

                    ComPtr<ID2D1GradientStopCollection> stopCollection;
                    if (SUCCEEDED(ctx->CreateGradientStopCollection(
                            stops,
                            static_cast<UINT32>(std::size(stops)),
                            D2D1_GAMMA_2_2,
                            D2D1_EXTEND_MODE_CLAMP,
                            stopCollection.GetAddressOf()))) {
                        const float startX = box.isRightToLeft
                            ? (box.rect.x + box.rect.width)
                            : box.rect.x;
                        const float endX = box.isRightToLeft
                            ? box.rect.x
                            : (box.rect.x + box.rect.width);
                        ComPtr<ID2D1LinearGradientBrush> gradBrush;
                        if (SUCCEEDED(ctx->CreateLinearGradientBrush(
                                D2D1::LinearGradientBrushProperties(
                                    D2D1::Point2F(startX, box.rect.y),
                                    D2D1::Point2F(endX, box.rect.y)),
                                stopCollection.Get(),
                                gradBrush.GetAddressOf()))) {
                            ctx->DrawTextLayout(
                                D2D1::Point2F(origin.x, origin.y),
                                layout.GetNative(),
                                gradBrush.Get(),
                                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                        }
                    }
                }

                ctx->PopAxisAlignedClip();
            }
        }
    }

    void DrawSoftGlow(
        ID2D1DeviceContext* ctx,
        TextLayoutEngine& textEngine,
        const ShapedTextLayout& layout,
        const core::LyricLine& line,
        const std::vector<WordUtf16Range>& wordRanges,
        core::Vec2 origin,
        std::int64_t positionMs,
        const core::VisualSettings& settings,
        const EffectiveTypographyColors& colors,
        float opacityMultiplier) {
        textEngine.DrawShadowOnly(ctx, layout, origin, settings.shadow, opacityMultiplier);

        const float intensity = std::clamp(settings.highlightIntensity, 0.1f, 2.0f);
        if (glowPrepared && glowCommandList && gaussianBlurEffect) {
            gaussianBlurEffect->SetInput(0, glowCommandList.Get());
            gaussianBlurEffect->SetValue(
                D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION,
                std::clamp(5.5f * intensity, 1.0f, 18.0f));
            gaussianBlurEffect->SetValue(
                D2D1_GAUSSIANBLUR_PROP_BORDER_MODE,
                D2D1_BORDER_MODE_SOFT);
            ctx->DrawImage(gaussianBlurEffect.Get(), D2D1::Point2F(origin.x, origin.y));
            if (intensity > 1.05f) {
                ctx->DrawImage(gaussianBlurEffect.Get(), D2D1::Point2F(origin.x, origin.y));
            }
        }

        const core::ColorRgba unfilled = ComputeUnfilledColor(colors);
        const core::ColorRgba filled = ComputeFilledColor(colors, settings.highlightIntensity);
        baseBrush->SetColor(ToD2DColor(unfilled, opacityMultiplier));
        highlightBrush->SetColor(ToD2DColor(filled, opacityMultiplier));

        IDWriteTextLayout* dwLayout = layout.GetNative();
        const DWRITE_TEXT_RANGE fullRange{0, layout.GetUtf16Length()};
        dwLayout->SetDrawingEffect(nullptr, fullRange);

        for (std::size_t i = 0; i < line.words.size(); ++i) {
            const float p = ComputeWordProgress(line.words[i], positionMs);
            if (p > 0.001f && wordRanges[i].length > 0) {
                dwLayout->SetDrawingEffect(
                    highlightBrush.Get(),
                    DWRITE_TEXT_RANGE{wordRanges[i].start, wordRanges[i].length});
            }
        }

        ctx->DrawTextLayout(
            D2D1::Point2F(origin.x, origin.y),
            dwLayout,
            baseBrush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        dwLayout->SetDrawingEffect(nullptr, fullRange);
    }

    void DrawSubtleWordPop(
        ID2D1DeviceContext* ctx,
        TextLayoutEngine& textEngine,
        const ShapedTextLayout& layout,
        const core::LyricLine& line,
        const std::vector<WordUtf16Range>& wordRanges,
        core::Vec2 origin,
        std::int64_t positionMs,
        const core::VisualSettings& settings,
        const EffectiveTypographyColors& colors,
        float opacityMultiplier) {
        textEngine.DrawShadowOnly(ctx, layout, origin, settings.shadow, opacityMultiplier);

        const core::ColorRgba unfilled = ComputeUnfilledColor(colors);
        const core::ColorRgba filled = ComputeFilledColor(colors, settings.highlightIntensity);
        baseBrush->SetColor(ToD2DColor(unfilled, opacityMultiplier));
        highlightBrush->SetColor(ToD2DColor(filled, opacityMultiplier));

        IDWriteTextLayout* dwLayout = layout.GetNative();
        const DWRITE_TEXT_RANGE fullRange{0, layout.GetUtf16Length()};
        dwLayout->SetDrawingEffect(nullptr, fullRange);

        const float intensity = std::clamp(settings.highlightIntensity, 0.2f, 1.8f);
        std::vector<std::pair<std::size_t, float>> poppingWords;

        for (std::size_t i = 0; i < line.words.size(); ++i) {
            const auto& range = wordRanges[i];
            if (range.length == 0) {
                continue;
            }
            const float pop = ComputePopEnvelope(line.words[i], positionMs);
            if (pop > 0.01f) {
                // Hide popping word in base pass so it renders cleanly at its lifted scale/offset.
                dwLayout->SetDrawingEffect(
                    transparentBrush.Get(),
                    DWRITE_TEXT_RANGE{range.start, range.length});
                poppingWords.emplace_back(i, pop);
            } else if (positionMs >= line.words[i].endMs) {
                dwLayout->SetDrawingEffect(
                    highlightBrush.Get(),
                    DWRITE_TEXT_RANGE{range.start, range.length});
            }
        }

        ctx->DrawTextLayout(
            D2D1::Point2F(origin.x, origin.y),
            dwLayout,
            baseBrush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        if (!poppingWords.empty()) {
            D2D1_MATRIX_3X2_F prevTransform{};
            ctx->GetTransform(&prevTransform);

            for (const auto& [wordIdx, pop] : poppingWords) {
                const auto& range = wordRanges[wordIdx];
                const auto boxes = layout.HitTestRange(range.start, range.length, origin);
                if (boxes.empty()) {
                    continue;
                }

                float minX = boxes[0].rect.x;
                float minY = boxes[0].rect.y;
                float maxX = boxes[0].rect.x + boxes[0].rect.width;
                float maxY = boxes[0].rect.y + boxes[0].rect.height;
                for (std::size_t b = 1; b < boxes.size(); ++b) {
                    minX = std::min(minX, boxes[b].rect.x);
                    minY = std::min(minY, boxes[b].rect.y);
                    maxX = std::max(maxX, boxes[b].rect.x + boxes[b].rect.width);
                    maxY = std::max(maxY, boxes[b].rect.y + boxes[b].rect.height);
                }

                const float cx = (minX + maxX) * 0.5f;
                const float cy = (minY + maxY) * 0.5f;
                const float scale = 1.0f + 0.065f * pop * intensity;
                const float liftY = -3.0f * pop * intensity;

                const D2D1_MATRIX_3X2_F popMatrix =
                    D2D1::Matrix3x2F::Translation(-cx, -cy) *
                    D2D1::Matrix3x2F::Scale(scale, scale) *
                    D2D1::Matrix3x2F::Translation(cx, cy + liftY) *
                    prevTransform;

                dwLayout->SetDrawingEffect(transparentBrush.Get(), fullRange);
                dwLayout->SetDrawingEffect(
                    highlightBrush.Get(),
                    DWRITE_TEXT_RANGE{range.start, range.length});

                ctx->SetTransform(popMatrix);
                ctx->PushAxisAlignedClip(
                    D2D1::RectF(minX - 6.0f, minY - 8.0f, maxX + 6.0f, maxY + 8.0f),
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                ctx->DrawTextLayout(
                    D2D1::Point2F(origin.x, origin.y),
                    dwLayout,
                    highlightBrush.Get(),
                    D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                ctx->PopAxisAlignedClip();
            }

            ctx->SetTransform(prevTransform);
        }

        dwLayout->SetDrawingEffect(nullptr, fullRange);
    }
};

KaraokeRenderer::KaraokeRenderer()
    : impl_(std::make_unique<Impl>()) {}

KaraokeRenderer::~KaraokeRenderer() = default;

void KaraokeRenderer::InvalidateDeviceResources() {
    if (!impl_) {
        return;
    }
    impl_->glowCommandList.Reset();
    impl_->glowPrepared = false;
    impl_->gaussianBlurEffect.Reset();
    impl_->transparentBrush.Reset();
    impl_->highlightBrush.Reset();
    impl_->baseBrush.Reset();
}

void KaraokeRenderer::PrepareWordGlow(
    ID2D1DeviceContext* ctx,
    const ShapedTextLayout& layout,
    const core::LyricLine& line,
    const std::vector<WordUtf16Range>& wordRanges,
    std::int64_t positionMs,
    const core::VisualSettings& settings,
    const EffectiveTypographyColors& colors) {
    impl_->glowPrepared = false;
    impl_->glowCommandList.Reset();

    const bool useWordSync =
        (settings.syncGranularity == core::SyncGranularity::WordByWord) &&
        (settings.highlightStyle == core::HighlightStyle::SoftGlow) &&
        !line.words.empty() &&
        wordRanges.size() == line.words.size();
    if (!useWordSync || !ctx || !layout.IsValid()) {
        return;
    }
    if (!impl_->EnsureResources(ctx) || !impl_->gaussianBlurEffect) {
        return;
    }

    bool anyGlowing = false;
    const core::ColorRgba filled = ComputeFilledColor(colors, settings.highlightIntensity);
    impl_->highlightBrush->SetColor(ToD2DColor(filled, 0.92f));

    IDWriteTextLayout* dwLayout = layout.GetNative();
    const DWRITE_TEXT_RANGE fullRange{0, layout.GetUtf16Length()};
    dwLayout->SetDrawingEffect(impl_->transparentBrush.Get(), fullRange);

    for (std::size_t i = 0; i < line.words.size(); ++i) {
        const auto& w = line.words[i];
        const bool isActive = (positionMs >= w.startMs && positionMs <= w.endMs + 120);
        if (isActive && wordRanges[i].length > 0) {
            dwLayout->SetDrawingEffect(
                impl_->highlightBrush.Get(),
                DWRITE_TEXT_RANGE{wordRanges[i].start, wordRanges[i].length});
            anyGlowing = true;
        }
    }

    if (!anyGlowing) {
        dwLayout->SetDrawingEffect(nullptr, fullRange);
        return;
    }

    ComPtr<ID2D1CommandList> cmdList;
    if (SUCCEEDED(ctx->CreateCommandList(cmdList.GetAddressOf())) && cmdList) {
        ComPtr<ID2D1Image> prevTarget;
        ctx->GetTarget(prevTarget.GetAddressOf());
        D2D1_MATRIX_3X2_F prevTransform{};
        ctx->GetTransform(&prevTransform);

        ctx->SetTarget(cmdList.Get());
        ctx->BeginDraw();
        ctx->SetTransform(D2D1::Matrix3x2F::Identity());
        ctx->DrawTextLayout(
            D2D1::Point2F(0.0f, 0.0f),
            dwLayout,
            impl_->highlightBrush.Get(),
            D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        const HRESULT hr = ctx->EndDraw();

        ctx->SetTransform(prevTransform);
        ctx->SetTarget(prevTarget.Get());

        if (SUCCEEDED(hr) && SUCCEEDED(cmdList->Close())) {
            impl_->glowCommandList = std::move(cmdList);
            impl_->glowPrepared = true;
        }
    }

    dwLayout->SetDrawingEffect(nullptr, fullRange);
}

void KaraokeRenderer::DrawActiveLine(
    ID2D1DeviceContext* ctx,
    TextLayoutEngine& textEngine,
    const ShapedTextLayout& layout,
    const core::LyricLine& line,
    const std::vector<WordUtf16Range>& wordRanges,
    core::Vec2 origin,
    std::int64_t positionMs,
    const core::VisualSettings& settings,
    const EffectiveTypographyColors& colors,
    float opacityMultiplier) {
    if (!ctx || !layout.IsValid()) {
        return;
    }

    const bool useWordSync =
        (settings.syncGranularity == core::SyncGranularity::WordByWord) &&
        !line.words.empty() &&
        wordRanges.size() == line.words.size();
    if (!useWordSync) {
        textEngine.DrawTextLayout(ctx, layout, origin, colors.active, settings.shadow, opacityMultiplier);
        return;
    }

    if (!impl_->EnsureResources(ctx)) {
        textEngine.DrawTextLayout(ctx, layout, origin, colors.active, settings.shadow, opacityMultiplier);
        return;
    }

    switch (settings.highlightStyle) {
    case core::HighlightStyle::SoftGlow:
        impl_->DrawSoftGlow(
            ctx, textEngine, layout, line, wordRanges, origin, positionMs, settings, colors, opacityMultiplier);
        break;
    case core::HighlightStyle::SubtleWordPop:
        impl_->DrawSubtleWordPop(
            ctx, textEngine, layout, line, wordRanges, origin, positionMs, settings, colors, opacityMultiplier);
        break;
    case core::HighlightStyle::ColorSweep:
    default:
        impl_->DrawColorSweep(
            ctx, textEngine, layout, line, wordRanges, origin, positionMs, settings, colors, opacityMultiplier);
        break;
    }
}

} // namespace lyrx::render
