#include "render/CardBackdrop.hpp"

#include "core/Logger.hpp"

#include <windows.h>

#include <d2d1_1.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <optional>

namespace lyrx::render {

using Microsoft::WRL::ComPtr;

namespace {

D2D1_COLOR_F ToD2DColor(const core::ColorRgba& c, float opacityMult = 1.0f) {
    return D2D1::ColorF(
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f),
        std::clamp(c.a * opacityMult, 0.0f, 1.0f));
}

} // namespace

struct CardBackdrop::Impl {
    std::optional<core::ImageBuffer> cachedImage;
    std::uint64_t uploadedGenerationId = 0;
    bool hasTrackAccent = false;
    core::ColorRgba trackAccent{};

    ComPtr<ID2D1Bitmap1> albumArtBitmap;
    ComPtr<ID2D1SolidColorBrush> solidBrush;
    ComPtr<ID2D1SolidColorBrush> borderBrush;
    ComPtr<ID2D1SolidColorBrush> accentBarBrush;

    void EnsureAlbumArtBitmap(ID2D1DeviceContext* ctx) {
        if (!ctx) {
            return;
        }
        if (!cachedImage.has_value() || cachedImage->width == 0 || cachedImage->height == 0) {
            albumArtBitmap.Reset();
            uploadedGenerationId = 0;
            return;
        }
        const std::size_t expectedBytes =
            static_cast<std::size_t>(cachedImage->width) *
            static_cast<std::size_t>(cachedImage->height) * 4u;
        if (cachedImage->bgraPixels.size() < expectedBytes) {
            albumArtBitmap.Reset();
            uploadedGenerationId = 0;
            return;
        }
        if (albumArtBitmap && uploadedGenerationId == cachedImage->generationId) {
            return;
        }

        const D2D1_SIZE_U size = D2D1::SizeU(cachedImage->width, cachedImage->height);
        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_NONE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));

        const UINT32 pitch = cachedImage->width * 4u;
        HRESULT hr = ctx->CreateBitmap(
            size,
            cachedImage->bgraPixels.data(),
            pitch,
            &props,
            albumArtBitmap.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Warn, "Render", "CreateBitmap(albumArt)", hr);
            albumArtBitmap.Reset();
            uploadedGenerationId = 0;
            return;
        }
        uploadedGenerationId = cachedImage->generationId;
    }

    bool EnsureBrushes(ID2D1DeviceContext* ctx) {
        if (!ctx) {
            return false;
        }
        if (!solidBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.72f),
                    solidBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        if (!borderBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f),
                    borderBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        if (!accentBarBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(0.45f, 0.80f, 1.0f, 0.95f),
                    accentBarBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        return true;
    }
};

CardBackdrop::CardBackdrop()
    : impl_(std::make_unique<Impl>()) {}

CardBackdrop::~CardBackdrop() = default;

void CardBackdrop::InvalidateDeviceResources() {
    if (!impl_) {
        return;
    }
    impl_->albumArtBitmap.Reset();
    impl_->uploadedGenerationId = 0;
    impl_->solidBrush.Reset();
    impl_->borderBrush.Reset();
    impl_->accentBarBrush.Reset();
}

void CardBackdrop::SetTrackContext(const core::MediaTrackInfo& track) {
    impl_->hasTrackAccent = track.hasAccentColor;
    impl_->trackAccent = track.accentColor;

    if (!track.thumbnail.has_value()) {
        impl_->cachedImage.reset();
        impl_->albumArtBitmap.Reset();
        impl_->uploadedGenerationId = 0;
        return;
    }

    if (!impl_->cachedImage.has_value() ||
        impl_->cachedImage->generationId != track.thumbnail->generationId) {
        impl_->cachedImage = track.thumbnail;
        impl_->albumArtBitmap.Reset();
        impl_->uploadedGenerationId = 0;
    }
}

core::RectF CardBackdrop::DrawCard(
    ID2D1DeviceContext* ctx,
    core::RectF cardBounds,
    const core::VisualSettings& settings,
    const core::ColorRgba& effectiveAccentColor) {
    const float pad = std::clamp(settings.card.paddingPx, 0.0f, 64.0f);
    core::RectF contentRect{
        cardBounds.x + pad,
        cardBounds.y + pad,
        std::max(1.0f, cardBounds.width - pad * 2.0f),
        std::max(1.0f, cardBounds.height - pad * 2.0f)
    };

    if (!ctx || !impl_->EnsureBrushes(ctx)) {
        return contentRect;
    }

    const float radius = std::max(0.0f, settings.card.cornerRadius);
    const float opacity = std::clamp(settings.card.backgroundOpacity, 0.0f, 1.0f);
    const D2D1_RECT_F rawRect = D2D1::RectF(
        cardBounds.x,
        cardBounds.y,
        cardBounds.x + cardBounds.width,
        cardBounds.y + cardBounds.height);
    const D2D1_ROUNDED_RECT rounded = D2D1::RoundedRect(rawRect, radius, radius);

    if (settings.card.backdrop != core::CardBackdropStyle::None && opacity > 0.001f) {
        D2D1_COLOR_F topColor = D2D1::ColorF(0.08f, 0.09f, 0.12f, opacity);
        D2D1_COLOR_F bottomColor = D2D1::ColorF(0.06f, 0.07f, 0.10f, opacity);
        D2D1_COLOR_F borderColor = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f);
        bool useGradient = false;

        switch (settings.card.backdrop) {
        case core::CardBackdropStyle::Acrylic: {
            const float a = std::clamp(opacity * 0.78f, 0.0f, 1.0f);
            topColor = D2D1::ColorF(0.11f, 0.13f, 0.17f, a);
            bottomColor = D2D1::ColorF(0.07f, 0.08f, 0.11f, a);
            borderColor = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f);
            useGradient = true;
            break;
        }
        case core::CardBackdropStyle::Mica: {
            const float a = std::clamp(opacity * 0.84f, 0.0f, 1.0f);
            topColor = D2D1::ColorF(0.13f, 0.14f, 0.18f, a);
            bottomColor = D2D1::ColorF(0.09f, 0.10f, 0.13f, a);
            borderColor = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f);
            useGradient = true;
            break;
        }
        case core::CardBackdropStyle::MatteLight:
            topColor = D2D1::ColorF(0.95f, 0.96f, 0.97f, opacity);
            borderColor = D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.12f);
            break;
        case core::CardBackdropStyle::MatteAlbumTinted: {
            const core::ColorRgba tint = impl_->hasTrackAccent ? impl_->trackAccent : effectiveAccentColor;
            topColor = D2D1::ColorF(
                std::clamp(0.07f + tint.r * 0.24f, 0.0f, 0.65f),
                std::clamp(0.08f + tint.g * 0.24f, 0.0f, 0.65f),
                std::clamp(0.10f + tint.b * 0.24f, 0.0f, 0.65f),
                opacity);
            bottomColor = D2D1::ColorF(
                std::clamp(0.05f + tint.r * 0.14f, 0.0f, 0.55f),
                std::clamp(0.06f + tint.g * 0.14f, 0.0f, 0.55f),
                std::clamp(0.08f + tint.b * 0.14f, 0.0f, 0.55f),
                opacity);
            borderColor = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.15f);
            useGradient = true;
            break;
        }
        case core::CardBackdropStyle::MatteDark:
        default:
            topColor = D2D1::ColorF(0.08f, 0.09f, 0.11f, opacity);
            borderColor = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f);
            break;
        }

        if (useGradient) {
            const D2D1_GRADIENT_STOP stops[] = {
                {0.0f, topColor},
                {1.0f, bottomColor}
            };
            ComPtr<ID2D1GradientStopCollection> stopCollection;
            ComPtr<ID2D1LinearGradientBrush> gradBrush;
            if (SUCCEEDED(ctx->CreateGradientStopCollection(
                    stops, 2, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, stopCollection.GetAddressOf())) &&
                SUCCEEDED(ctx->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(
                        D2D1::Point2F(rawRect.left, rawRect.top),
                        D2D1::Point2F(rawRect.left, rawRect.bottom)),
                    stopCollection.Get(),
                    gradBrush.GetAddressOf()))) {
                ctx->FillRoundedRectangle(rounded, gradBrush.Get());
            } else {
                impl_->solidBrush->SetColor(topColor);
                ctx->FillRoundedRectangle(rounded, impl_->solidBrush.Get());
            }
        } else {
            impl_->solidBrush->SetColor(topColor);
            ctx->FillRoundedRectangle(rounded, impl_->solidBrush.Get());
        }

        if (settings.card.backdrop == core::CardBackdropStyle::Acrylic) {
            // Subtle frosted top specular highlight inside card bounds.
            impl_->solidBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f * opacity));
            ctx->DrawRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(rawRect.left + 1.0f, rawRect.top + 1.0f, rawRect.right - 1.0f, rawRect.bottom - 1.0f),
                    std::max(0.0f, radius - 1.0f),
                    std::max(0.0f, radius - 1.0f)),
                impl_->solidBrush.Get(),
                1.0f);
        }

        if (settings.card.showHairlineBorder) {
            impl_->borderBrush->SetColor(borderColor);
            ctx->DrawRoundedRectangle(rounded, impl_->borderBrush.Get(), 1.0f);
        }
    }

    if (settings.card.showAlbumArt) {
        impl_->EnsureAlbumArtBitmap(ctx);
        if (impl_->albumArtBitmap) {
            const float maxArt = std::min(68.0f, contentRect.height);
            const float artSize = std::clamp(maxArt, 24.0f, std::max(24.0f, contentRect.width * 0.25f));
            if (contentRect.width > artSize + 32.0f) {
                const float artX = contentRect.x;
                const float artY = contentRect.y + (contentRect.height - artSize) * 0.5f;
                const D2D1_RECT_F artRect = D2D1::RectF(artX, artY, artX + artSize, artY + artSize);
                const float artRadius = std::min(8.0f, artSize * 0.18f);

                ComPtr<ID2D1Factory> factory;
                ctx->GetFactory(factory.GetAddressOf());
                ComPtr<ID2D1RoundedRectangleGeometry> artClipGeo;
                if (factory &&
                    SUCCEEDED(factory->CreateRoundedRectangleGeometry(
                        D2D1::RoundedRect(artRect, artRadius, artRadius),
                        artClipGeo.GetAddressOf()))) {
                    ctx->PushLayer(
                        D2D1::LayerParameters1(D2D1::InfiniteRect(), artClipGeo.Get()),
                        nullptr);
                    ctx->DrawBitmap(
                        impl_->albumArtBitmap.Get(),
                        artRect,
                        1.0f,
                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                    ctx->PopLayer();
                } else {
                    ctx->DrawBitmap(
                        impl_->albumArtBitmap.Get(),
                        artRect,
                        1.0f,
                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
                }

                impl_->borderBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
                ctx->DrawRoundedRectangle(
                    D2D1::RoundedRect(artRect, artRadius, artRadius),
                    impl_->borderBrush.Get(),
                    1.0f);

                const float gap = std::clamp(pad * 0.75f, 8.0f, 16.0f);
                contentRect.x += artSize + gap;
                contentRect.width = std::max(1.0f, contentRect.width - (artSize + gap));
            }
        }
    }

    if (settings.activePreset == core::PresetId::Editorial) {
        constexpr float kEditorialIndent = 14.0f;
        if (contentRect.width > kEditorialIndent + 24.0f) {
            contentRect.x += kEditorialIndent;
            contentRect.width -= kEditorialIndent;
        }
    }

    return contentRect;
}

void CardBackdrop::DrawEditorialAccentBar(
    ID2D1DeviceContext* ctx,
    core::RectF activeLineBounds,
    const core::ColorRgba& accentColor,
    float opacity) {
    if (!ctx || activeLineBounds.height <= 2.0f || opacity <= 0.001f || !impl_->EnsureBrushes(ctx)) {
        return;
    }

    const float barW = 3.0f;
    const float barX = activeLineBounds.x - 11.0f;
    const float inset = std::min(4.0f, activeLineBounds.height * 0.15f);
    const D2D1_ROUNDED_RECT barRect = D2D1::RoundedRect(
        D2D1::RectF(
            barX,
            activeLineBounds.y + inset,
            barX + barW,
            activeLineBounds.y + activeLineBounds.height - inset),
        barW * 0.5f,
        barW * 0.5f);

    impl_->accentBarBrush->SetColor(ToD2DColor(accentColor, opacity));
    ctx->FillRoundedRectangle(barRect, impl_->accentBarBrush.Get());
}

} // namespace lyrx::render
