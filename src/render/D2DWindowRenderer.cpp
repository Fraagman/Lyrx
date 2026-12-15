#include "render/D2DWindowRenderer.hpp"

#include "core/Logger.hpp"
#include "render/AnimationEngine.hpp"
#include "render/CardBackdrop.hpp"
#include "render/KaraokeRenderer.hpp"
#include "render/PerspectiveWarp.hpp"
#include "render/TextLayoutEngine.hpp"

#include <windows.h>

#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d3d11_1.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <unordered_map>
#include <vector>

namespace lyrx::render {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;

float EaseOutCubic(float t) {
    const float u = 1.0f - std::clamp(t, 0.0f, 1.0f);
    return 1.0f - u * u * u;
}

D2D1_COLOR_F ToD2DColor(const core::ColorRgba& c, float opacityMult = 1.0f) {
    return D2D1::ColorF(
        std::clamp(c.r, 0.0f, 1.0f),
        std::clamp(c.g, 0.0f, 1.0f),
        std::clamp(c.b, 0.0f, 1.0f),
        std::clamp(c.a * opacityMult, 0.0f, 1.0f));
}

bool IsSideSpine(core::LayoutOrientation orientation) noexcept {
    return orientation == core::LayoutOrientation::SideSpineCW ||
           orientation == core::LayoutOrientation::SideSpineCCW;
}

} // namespace

struct D2DWindowRenderer::Impl {
    HWND hwnd = nullptr;
    std::uint32_t pixelWidth = 1;
    std::uint32_t pixelHeight = 1;
    float dpiScale = 1.0f;

    core::VisualSettings visualSettings{};
    core::MediaTrackInfo trackContext{};
    core::LyricsDocument lyricsDoc{};
    std::int64_t positionMs = 0;
    core::PlaybackStatus playbackStatus = core::PlaybackStatus::Stopped;
    bool idlePreview = true;

    // Subsystems
    TextLayoutEngine textEngine;
    KaraokeRenderer karaokeRenderer;
    AnimationEngine animationEngine;
    CardBackdrop cardBackdrop;
    PerspectiveWarp perspectiveWarp;

    // Layout cache (invalidated on document, visual settings, resize, or device reset)
    struct CachedLineEntry {
        ShapedTextLayout layout;
        std::vector<WordUtf16Range> wordRanges;
        bool isActiveScale = false;
    };
    std::unordered_map<int, CachedLineEntry> lineLayoutCache;
    std::vector<ShapedTextLayout> plainLineCache;
    ShapedTextLayout idlePrimaryLayout;
    ShapedTextLayout noLyricsTitleLayout;
    ShapedTextLayout noLyricsSubLayout;
    ShapedTextLayout estimatedTagLayout;
    float cachedContentWidth = -1.0f;
    float cachedContentHeight = -1.0f;

    // Device-independent resources
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<IDWriteFactory> dwriteFactory;

    // Device-dependent resources
    ComPtr<ID3D11Device> d3dDevice;
    ComPtr<ID3D11DeviceContext> d3dContext;
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIFactory2> dxgiFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2dContext;
    ComPtr<IDCompositionDevice> dcompDevice;
    ComPtr<IDCompositionTarget> dcompTarget;
    ComPtr<IDCompositionVisual> dcompVisual;
    ComPtr<IDXGISwapChain1> swapChain;
    ComPtr<ID2D1Bitmap1> targetBitmap;

    ComPtr<ID2D1SolidColorBrush> utilBrush;

    void InvalidateLayoutCache() {
        lineLayoutCache.clear();
        plainLineCache.clear();
        idlePrimaryLayout = {};
        noLyricsTitleLayout = {};
        noLyricsSubLayout = {};
        estimatedTagLayout = {};
        cachedContentWidth = -1.0f;
        cachedContentHeight = -1.0f;
    }

    core::Result<void> CreateDeviceIndependentResources() {
        if (!d2dFactory) {
            D2D1_FACTORY_OPTIONS options{};
#if defined(_DEBUG)
            options.debugLevel = D2D1_DEBUG_LEVEL_INFORMATION;
#endif
            HRESULT hr = D2D1CreateFactory(
                D2D1_FACTORY_TYPE_SINGLE_THREADED,
                __uuidof(ID2D1Factory1),
                &options,
                reinterpret_cast<void**>(d2dFactory.ReleaseAndGetAddressOf()));
            if (FAILED(hr)) {
                core::Logger::LogHr(core::LogLevel::Error, "Render", "D2D1CreateFactory", hr);
                return core::Result<void>::Err(core::ErrorCode::Win32Failure, "D2D1CreateFactory failed", hr);
            }
        }

        if (!dwriteFactory) {
            HRESULT hr = DWriteCreateFactory(
                DWRITE_FACTORY_TYPE_SHARED,
                __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(dwriteFactory.ReleaseAndGetAddressOf()));
            if (FAILED(hr)) {
                core::Logger::LogHr(core::LogLevel::Error, "Render", "DWriteCreateFactory", hr);
                return core::Result<void>::Err(core::ErrorCode::Win32Failure, "DWriteCreateFactory failed", hr);
            }
        }

        if (!textEngine.Initialize(dwriteFactory.Get())) {
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "TextLayoutEngine::Initialize failed");
        }
        textEngine.Configure(visualSettings.typography);
        perspectiveWarp.Initialize(dwriteFactory.Get());

        return core::Result<void>::Ok();
    }

    void ReleaseDeviceDependentResources() {
        textEngine.InvalidateDeviceResources();
        karaokeRenderer.InvalidateDeviceResources();
        cardBackdrop.InvalidateDeviceResources();
        perspectiveWarp.InvalidateDeviceResources();
        InvalidateLayoutCache();

        if (d2dContext) {
            d2dContext->SetTarget(nullptr);
        }
        utilBrush.Reset();
        targetBitmap.Reset();
        swapChain.Reset();
        dcompVisual.Reset();
        dcompTarget.Reset();
        dcompDevice.Reset();
        d2dContext.Reset();
        d2dDevice.Reset();
        dxgiFactory.Reset();
        dxgiDevice.Reset();
        d3dContext.Reset();
        d3dDevice.Reset();
    }

    core::Result<void> CreateSwapChainTarget() {
        if (!swapChain || !d2dContext) {
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "Missing swapChain or d2dContext");
        }

        ComPtr<IDXGISurface> dxgiSurface;
        HRESULT hr = swapChain->GetBuffer(0, IID_PPV_ARGS(dxgiSurface.GetAddressOf()));
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "swapChain->GetBuffer", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "swapChain->GetBuffer failed", hr);
        }

        const float dpi = 96.0f * dpiScale;
        const D2D1_BITMAP_PROPERTIES1 bitmapProps = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            dpi,
            dpi);

        hr = d2dContext->CreateBitmapFromDxgiSurface(
            dxgiSurface.Get(),
            &bitmapProps,
            targetBitmap.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateBitmapFromDxgiSurface", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "CreateBitmapFromDxgiSurface failed", hr);
        }

        d2dContext->SetTarget(targetBitmap.Get());
        d2dContext->SetDpi(dpi, dpi);
        return core::Result<void>::Ok();
    }

    core::Result<void> CreateDeviceDependentResources() {
        ReleaseDeviceDependentResources();

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#if defined(_DEBUG)
        flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
        const D3D_FEATURE_LEVEL featureLevels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0
        };

        HRESULT hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            flags,
            featureLevels,
            ARRAYSIZE(featureLevels),
            D3D11_SDK_VERSION,
            d3dDevice.ReleaseAndGetAddressOf(),
            nullptr,
            d3dContext.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            flags &= ~D3D11_CREATE_DEVICE_DEBUG;
            hr = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_HARDWARE,
                nullptr,
                flags,
                featureLevels,
                ARRAYSIZE(featureLevels),
                D3D11_SDK_VERSION,
                d3dDevice.ReleaseAndGetAddressOf(),
                nullptr,
                d3dContext.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr,
                D3D_DRIVER_TYPE_WARP,
                nullptr,
                flags,
                featureLevels,
                ARRAYSIZE(featureLevels),
                D3D11_SDK_VERSION,
                d3dDevice.ReleaseAndGetAddressOf(),
                nullptr,
                d3dContext.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "D3D11CreateDevice", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "D3D11CreateDevice failed", hr);
        }

        hr = d3dDevice.As(&dxgiDevice);
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "d3dDevice.As(IDXGIDevice)", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "IDXGIDevice query failed", hr);
        }

        ComPtr<IDXGIAdapter> adapter;
        hr = dxgiDevice->GetAdapter(adapter.GetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "dxgiDevice->GetAdapter", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "GetAdapter failed", hr);
        }

        hr = adapter->GetParent(IID_PPV_ARGS(dxgiFactory.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "adapter->GetParent(IDXGIFactory2)", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "GetParent(IDXGIFactory2) failed", hr);
        }

        hr = d2dFactory->CreateDevice(dxgiDevice.Get(), d2dDevice.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "d2dFactory->CreateDevice", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "d2dFactory->CreateDevice failed", hr);
        }

        hr = d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dContext.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateDeviceContext", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "CreateDeviceContext failed", hr);
        }

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = std::max<UINT>(1, pixelWidth);
        scDesc.Height = std::max<UINT>(1, pixelHeight);
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.Stereo = FALSE;
        scDesc.SampleDesc.Count = 1;
        scDesc.SampleDesc.Quality = 0;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
        scDesc.Flags = 0;

        hr = dxgiFactory->CreateSwapChainForComposition(
            d3dDevice.Get(),
            &scDesc,
            nullptr,
            swapChain.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateSwapChainForComposition", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "CreateSwapChainForComposition failed", hr);
        }

        hr = DCompositionCreateDevice(
            dxgiDevice.Get(),
            IID_PPV_ARGS(dcompDevice.ReleaseAndGetAddressOf()));
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "DCompositionCreateDevice", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "DCompositionCreateDevice failed", hr);
        }

        hr = dcompDevice->CreateTargetForHwnd(hwnd, TRUE, dcompTarget.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateTargetForHwnd", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "CreateTargetForHwnd failed", hr);
        }

        hr = dcompDevice->CreateVisual(dcompVisual.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "CreateVisual", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "CreateVisual failed", hr);
        }

        hr = dcompVisual->SetContent(swapChain.Get());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "dcompVisual->SetContent", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "dcompVisual->SetContent failed", hr);
        }

        hr = dcompTarget->SetRoot(dcompVisual.Get());
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "dcompTarget->SetRoot", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "dcompTarget->SetRoot failed", hr);
        }

        hr = dcompDevice->Commit();
        if (FAILED(hr)) {
            core::Logger::LogHr(core::LogLevel::Error, "Render", "dcompDevice->Commit", hr);
            return core::Result<void>::Err(core::ErrorCode::Win32Failure, "dcompDevice->Commit failed", hr);
        }

        auto targetRes = CreateSwapChainTarget();
        if (!targetRes.ok()) {
            return targetRes;
        }

        d2dContext->CreateSolidColorBrush(
            D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
            utilBrush.ReleaseAndGetAddressOf());

        return core::Result<void>::Ok();
    }

    [[nodiscard]] core::Vec2 GetViewportDip() const noexcept {
        return core::Vec2{
            static_cast<float>(pixelWidth) / dpiScale,
            static_cast<float>(pixelHeight) / dpiScale
        };
    }

    [[nodiscard]] core::Vec2 GetLogicalSizeDip() const noexcept {
        const core::Vec2 vp = GetViewportDip();
        if (IsSideSpine(visualSettings.orientation)) {
            return core::Vec2{vp.y, vp.x};
        }
        return vp;
    }

    [[nodiscard]] D2D1_MATRIX_3X2_F GetOrientationMatrix() const noexcept {
        const core::Vec2 vp = GetViewportDip();
        const core::Vec2 logical = GetLogicalSizeDip();

        switch (visualSettings.orientation) {
        case core::LayoutOrientation::SideSpineCW:
            return D2D1::Matrix3x2F::Translation(-logical.x * 0.5f, -logical.y * 0.5f) *
                   D2D1::Matrix3x2F::Rotation(90.0f) *
                   D2D1::Matrix3x2F::Translation(vp.x * 0.5f, vp.y * 0.5f);
        case core::LayoutOrientation::SideSpineCCW:
            return D2D1::Matrix3x2F::Translation(-logical.x * 0.5f, -logical.y * 0.5f) *
                   D2D1::Matrix3x2F::Rotation(-90.0f) *
                   D2D1::Matrix3x2F::Translation(vp.x * 0.5f, vp.y * 0.5f);
        case core::LayoutOrientation::VerticalPanel:
        case core::LayoutOrientation::HorizontalBar:
        default:
            return D2D1::Matrix3x2F::Identity();
        }
    }

    [[nodiscard]] core::ShadowSettings GetEffectiveShadow() const noexcept {
        core::ShadowSettings s = visualSettings.shadow;
        if (visualSettings.warp.enabled && std::abs(visualSettings.warp.surfaceShadowAngleDeg - 90.0f) > 0.1f) {
            s.angleDeg = visualSettings.warp.surfaceShadowAngleDeg;
        }
        return s;
    }

    [[nodiscard]] core::RectF EstimateContentRect(core::RectF cardBounds) const noexcept {
        const float pad = std::clamp(visualSettings.card.paddingPx, 0.0f, 64.0f);
        core::RectF content{
            cardBounds.x + pad,
            cardBounds.y + pad,
            std::max(1.0f, cardBounds.width - pad * 2.0f),
            std::max(1.0f, cardBounds.height - pad * 2.0f)
        };
        if (visualSettings.card.showAlbumArt && trackContext.thumbnail.has_value() &&
            trackContext.thumbnail->width > 0 && trackContext.thumbnail->height > 0) {
            const float maxArt = std::min(68.0f, content.height);
            const float artSize = std::clamp(maxArt, 24.0f, std::max(24.0f, content.width * 0.25f));
            if (content.width > artSize + 32.0f) {
                const float gap = std::clamp(pad * 0.75f, 8.0f, 16.0f);
                content.x += artSize + gap;
                content.width = std::max(1.0f, content.width - (artSize + gap));
            }
        }
        if (visualSettings.activePreset == core::PresetId::Editorial && content.width > 38.0f) {
            content.x += 14.0f;
            content.width -= 14.0f;
        }
        return content;
    }

    CachedLineEntry& GetOrCreateLineLayout(
        int lineIdx,
        float contentW,
        float contentH,
        bool isActive,
        const core::ShadowSettings& shadow) {
        const float activeScale = (visualSettings.activePreset == core::PresetId::FocusStack) ? 1.06f : 1.0f;
        const float inactiveScale = (visualSettings.activePreset == core::PresetId::FocusStack) ? 0.86f : 0.90f;
        const float desiredScale = isActive ? activeScale : inactiveScale;

        auto it = lineLayoutCache.find(lineIdx);
        if (it != lineLayoutCache.end() && it->second.isActiveScale == isActive && it->second.layout.IsValid()) {
            return it->second;
        }

        CachedLineEntry entry{};
        entry.isActiveScale = isActive;
        const auto& line = lyricsDoc.lines[static_cast<std::size_t>(lineIdx)];
        if (isActive && !line.words.empty()) {
            entry.layout = textEngine.CreateKaraokeLayout(
                line, contentW, contentH, desiredScale, entry.wordRanges);
        } else {
            entry.layout = textEngine.CreateLayout(
                line.text, contentW, contentH, desiredScale);
        }
        textEngine.PrepareShadow(d2dContext.Get(), entry.layout, shadow);

        auto [insertedIt, ok] = lineLayoutCache.insert_or_assign(lineIdx, std::move(entry));
        return insertedIt->second;
    }

    void PrepareSceneLayouts(
        const FrameAnimationState& anim,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow,
        const core::RectF& contentRect) {
        if (std::abs(cachedContentWidth - contentRect.width) > 0.5f ||
            std::abs(cachedContentHeight - contentRect.height) > 0.5f) {
            InvalidateLayoutCache();
            cachedContentWidth = contentRect.width;
            cachedContentHeight = contentRect.height;
        }

        const bool noTrack = idlePreview || (trackContext.title.empty() && trackContext.artist.empty());
        if (noTrack) {
            if (!idlePrimaryLayout.IsValid()) {
                const float scale = std::clamp(20.0f / std::max(12.0f, visualSettings.typography.fontSize), 0.55f, 1.0f);
                idlePrimaryLayout = textEngine.CreateLayout(
                    "Lyrx is ready \u2014 play a song on Spotify or YouTube, or right-click to customize",
                    contentRect.width,
                    contentRect.height,
                    scale);
                textEngine.PrepareShadow(d2dContext.Get(), idlePrimaryLayout, shadow);
            }
            return;
        }

        if (lyricsDoc.lines.empty()) {
            if (!noLyricsTitleLayout.IsValid()) {
                const std::string heading = trackContext.artist.empty()
                    ? trackContext.title
                    : (trackContext.artist + " \u2014 " + trackContext.title);
                const float titleScale = std::clamp(22.0f / std::max(12.0f, visualSettings.typography.fontSize), 0.55f, 1.0f);
                noLyricsTitleLayout = textEngine.CreateLayout(
                    heading, contentRect.width, contentRect.height * 0.65f, titleScale, std::nullopt, true);
                textEngine.PrepareShadow(d2dContext.Get(), noLyricsTitleLayout, shadow);

                const float subScale = std::clamp(13.0f / std::max(12.0f, visualSettings.typography.fontSize), 0.35f, 0.75f);
                noLyricsSubLayout = textEngine.CreateLayout(
                    "Playing \u2022 Waiting for synced lyrics",
                    contentRect.width,
                    contentRect.height * 0.35f,
                    subScale,
                    std::nullopt,
                    true);
                textEngine.PrepareShadow(d2dContext.Get(), noLyricsSubLayout, shadow);
            }
            return;
        }

        if (anim.isEstimatedScroll) {
            if (plainLineCache.size() != lyricsDoc.lines.size()) {
                plainLineCache.clear();
                plainLineCache.reserve(lyricsDoc.lines.size());
                for (const auto& line : lyricsDoc.lines) {
                    const std::string text = line.text.empty() ? " " : line.text;
                    auto layout = textEngine.CreateLayout(text, contentRect.width, contentRect.height, 0.90f);
                    textEngine.PrepareShadow(d2dContext.Get(), layout, shadow);
                    plainLineCache.push_back(std::move(layout));
                }
            }
            if (!estimatedTagLayout.IsValid()) {
                const float tagScale = std::clamp(11.0f / std::max(10.0f, visualSettings.typography.fontSize), 0.25f, 0.70f);
                estimatedTagLayout = textEngine.CreateLayout(
                    "Estimated scroll",
                    130.0f,
                    22.0f,
                    tagScale,
                    core::TextAlign::Right,
                    true);
            }
            return;
        }

        if (anim.inInstrumentalGap) {
            return;
        }

        const int totalLines = static_cast<int>(lyricsDoc.lines.size());
        const int activeIdx = std::clamp(anim.activeLineIndex, 0, totalLines - 1);
        const int visibleCount = std::max<int>(1, static_cast<int>(visualSettings.visibleLineCount));
        const int windowRadius = std::max(1, visibleCount);
        const int minIdx = std::max(0, activeIdx - windowRadius);
        const int maxIdx = std::min(totalLines - 1, activeIdx + windowRadius);

        for (int i = minIdx; i <= maxIdx; ++i) {
            GetOrCreateLineLayout(i, contentRect.width, contentRect.height, i == activeIdx, shadow);
        }
        if (anim.previousLineIndex >= 0 && anim.previousLineIndex < totalLines &&
            (anim.previousLineIndex < minIdx || anim.previousLineIndex > maxIdx)) {
            GetOrCreateLineLayout(anim.previousLineIndex, contentRect.width, contentRect.height, false, shadow);
        }

        auto activeIt = lineLayoutCache.find(activeIdx);
        if (activeIt != lineLayoutCache.end()) {
            karaokeRenderer.PrepareWordGlow(
                d2dContext.Get(),
                activeIt->second.layout,
                lyricsDoc.lines[static_cast<std::size_t>(activeIdx)],
                activeIt->second.wordRanges,
                anim.effectivePositionMs,
                visualSettings,
                colors);
        }
    }

    void DrawBreathingDots(
        const FrameAnimationState& anim,
        const core::RectF& contentRect,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        if (!utilBrush) {
            return;
        }
        const float cx = contentRect.x + contentRect.width * 0.5f;
        const float cy = contentRect.y + contentRect.height * 0.5f;
        const float baseRadius = std::clamp(visualSettings.typography.fontSize * 0.19f, 4.0f, 8.5f);
        const float spacing = baseRadius * 4.0f;

        const float shadowRad = shadow.angleDeg * (kPi / 180.0f);
        const float sdx = std::cos(shadowRad) * shadow.offsetPx;
        const float sdy = std::sin(shadowRad) * shadow.offsetPx;

        for (int i = 0; i < 3; ++i) {
            const float x = cx + static_cast<float>(i - 1) * spacing;
            const auto& dot = anim.breathingDots[static_cast<std::size_t>(i)];
            const float r = baseRadius * dot.scale;

            if (shadow.enabled && shadow.opacity > 0.01f) {
                utilBrush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, shadow.opacity * dot.alpha * 0.7f));
                d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + sdx, cy + sdy), r, r), utilBrush.Get());
            }

            utilBrush->SetColor(ToD2DColor(colors.highlight, dot.alpha));
            d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, cy), r, r), utilBrush.Get());
        }
    }

    void DrawEstimatedScrollBlock(
        const FrameAnimationState& anim,
        const core::RectF& contentRect,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        if (plainLineCache.empty()) {
            return;
        }

        const float lineGap = std::clamp(visualSettings.typography.fontSize * 0.35f, 6.0f, 16.0f);
        std::vector<float> lineHeights(plainLineCache.size(), 0.0f);
        float totalHeight = 0.0f;
        for (std::size_t i = 0; i < plainLineCache.size(); ++i) {
            const float h = std::max(14.0f, plainLineCache[i].GetMeasuredSize().y);
            lineHeights[i] = h;
            totalHeight += h + lineGap;
        }
        if (totalHeight > lineGap) {
            totalHeight -= lineGap;
        }

        const float scrollable = std::max(0.0f, totalHeight - contentRect.height * 0.70f);
        const float scrollY = anim.estimatedScrollProgress * scrollable;
        float cursorY = contentRect.y + contentRect.height * 0.15f - scrollY;

        d2dContext->PushAxisAlignedClip(
            D2D1::RectF(
                contentRect.x - 4.0f,
                contentRect.y,
                contentRect.x + contentRect.width + 4.0f,
                contentRect.y + contentRect.height),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const float focusCenterY = contentRect.y + contentRect.height * 0.45f;
        for (std::size_t i = 0; i < plainLineCache.size(); ++i) {
            const float h = lineHeights[i];
            if (cursorY + h >= contentRect.y && cursorY <= contentRect.y + contentRect.height) {
                const float lineCenterY = cursorY + h * 0.5f;
                const float distNorm = std::clamp(
                    std::abs(lineCenterY - focusCenterY) / std::max(1.0f, contentRect.height * 0.55f),
                    0.0f,
                    1.0f);
                const float alpha = 1.0f - 0.52f * distNorm;
                textEngine.DrawTextLayout(
                    d2dContext.Get(),
                    plainLineCache[i],
                    core::Vec2{contentRect.x, cursorY},
                    colors.active,
                    shadow,
                    alpha);
            }
            cursorY += h + lineGap;
        }

        d2dContext->PopAxisAlignedClip();

        if (estimatedTagLayout.IsValid() && utilBrush) {
            const core::Vec2 tagSize = estimatedTagLayout.GetMeasuredSize();
            const float pillW = std::max(96.0f, tagSize.x + 14.0f);
            const float pillH = 18.0f;
            const float pillX = contentRect.x + contentRect.width - pillW;
            const float pillY = contentRect.y + contentRect.height - pillH;
            utilBrush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.58f));
            d2dContext->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(pillX, pillY, pillX + pillW, pillY + pillH), 9.0f, 9.0f),
                utilBrush.Get());

            const core::ColorRgba mutedTagColor{colors.inactive.r, colors.inactive.g, colors.inactive.b, 0.75f};
            const core::ShadowSettings noShadow{false};
            textEngine.DrawTextLayout(
                d2dContext.Get(),
                estimatedTagLayout,
                core::Vec2{pillX + pillW - 137.0f, pillY + 1.5f},
                mutedTagColor,
                noShadow,
                1.0f);
        }
    }

    void DrawSyncedLyrics(
        const FrameAnimationState& anim,
        const core::RectF& contentRect,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        const int totalLines = static_cast<int>(lyricsDoc.lines.size());
        if (totalLines == 0) {
            return;
        }

        const int activeIdx = std::clamp(anim.activeLineIndex, 0, totalLines - 1);
        const int visibleCount = std::max<int>(1, static_cast<int>(visualSettings.visibleLineCount));
        const float lineGap = std::clamp(visualSettings.typography.fontSize * 0.28f, 4.0f, 16.0f);

        d2dContext->PushAxisAlignedClip(
            D2D1::RectF(
                contentRect.x - 16.0f,
                contentRect.y - 4.0f,
                contentRect.x + contentRect.width + 16.0f,
                contentRect.y + contentRect.height + 4.0f),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        if (visibleCount == 1) {
            auto activeIt = lineLayoutCache.find(activeIdx);
            if (activeIt != lineLayoutCache.end() && activeIt->second.layout.IsValid()) {
                const float h = activeIt->second.layout.GetMeasuredSize().y;
                const float centerY = contentRect.y + (contentRect.height - h) * 0.5f;

                if (visualSettings.transitionMode == core::TransitionMode::Crossfade &&
                    anim.crossfadeProgress < 1.0f &&
                    anim.previousLineIndex >= 0 && anim.previousLineIndex < totalLines) {
                    const float easeIn = EaseOutCubic(anim.crossfadeProgress);
                    const float easeOut = 1.0f - easeIn;

                    auto prevIt = lineLayoutCache.find(anim.previousLineIndex);
                    if (prevIt != lineLayoutCache.end() && prevIt->second.layout.IsValid()) {
                        const float ph = prevIt->second.layout.GetMeasuredSize().y;
                        const float prevY = contentRect.y + (contentRect.height - ph) * 0.5f;
                        textEngine.DrawTextLayout(
                            d2dContext.Get(),
                            prevIt->second.layout,
                            core::Vec2{contentRect.x, prevY},
                            colors.active,
                            shadow,
                            easeOut);
                    }

                    karaokeRenderer.DrawActiveLine(
                        d2dContext.Get(),
                        textEngine,
                        activeIt->second.layout,
                        lyricsDoc.lines[static_cast<std::size_t>(activeIdx)],
                        activeIt->second.wordRanges,
                        core::Vec2{contentRect.x, centerY},
                        anim.effectivePositionMs,
                        visualSettings,
                        colors,
                        easeIn);
                } else {
                    const float slideShift = (visualSettings.transitionMode == core::TransitionMode::VerticalSlide)
                        ? (static_cast<float>(activeIdx) - anim.scrollLinePosition) * (h + lineGap)
                        : 0.0f;

                    karaokeRenderer.DrawActiveLine(
                        d2dContext.Get(),
                        textEngine,
                        activeIt->second.layout,
                        lyricsDoc.lines[static_cast<std::size_t>(activeIdx)],
                        activeIt->second.wordRanges,
                        core::Vec2{contentRect.x, centerY - slideShift},
                        anim.effectivePositionMs,
                        visualSettings,
                        colors,
                        1.0f);
                }

                if (visualSettings.activePreset == core::PresetId::Editorial) {
                    cardBackdrop.DrawEditorialAccentBar(
                        d2dContext.Get(),
                        core::RectF{contentRect.x, centerY, contentRect.width, h},
                        colors.highlight,
                        1.0f);
                }
            }
            d2dContext->PopAxisAlignedClip();
            return;
        }

        // Multi-line stack (HorizontalBar 2-line, VerticalPanel 3/5-line FocusStack, etc.)
        const bool isCompactTwoLine =
            (visualSettings.orientation == core::LayoutOrientation::HorizontalBar ||
             IsSideSpine(visualSettings.orientation)) &&
            visibleCount == 2;

        const float scrollIdx = (visualSettings.transitionMode == core::TransitionMode::VerticalSlide)
            ? anim.scrollLinePosition
            : static_cast<float>(activeIdx);

        const float centerAnchor = isCompactTwoLine ? 0.34f : 0.50f;
        const float anchorY = contentRect.y + contentRect.height * centerAnchor;

        auto activeIt = lineLayoutCache.find(activeIdx);
        const float activeH = (activeIt != lineLayoutCache.end() && activeIt->second.layout.IsValid())
            ? std::max(16.0f, activeIt->second.layout.GetMeasuredSize().y)
            : visualSettings.typography.fontSize * visualSettings.typography.lineSpacingMultiplier;

        const float scrollDelta = static_cast<float>(activeIdx) - scrollIdx;
        const float activeTopY = anchorY - activeH * 0.5f + scrollDelta * (activeH + lineGap);

        const int halfSpan = isCompactTwoLine ? 1 : std::max(1, visibleCount / 2 + 1);
        const int startIdx = std::max(0, activeIdx - halfSpan);
        const int endIdx = std::min(totalLines - 1, activeIdx + halfSpan);

        // Position lines above activeIdx going upward, and lines below activeIdx going downward.
        std::vector<float> lineTopY(static_cast<std::size_t>(endIdx - startIdx + 1), 0.0f);
        lineTopY[static_cast<std::size_t>(activeIdx - startIdx)] = activeTopY;

        float upCursor = activeTopY;
        for (int i = activeIdx - 1; i >= startIdx; --i) {
            auto it = lineLayoutCache.find(i);
            const float h = (it != lineLayoutCache.end() && it->second.layout.IsValid())
                ? std::max(14.0f, it->second.layout.GetMeasuredSize().y)
                : activeH;
            upCursor -= (h + lineGap);
            lineTopY[static_cast<std::size_t>(i - startIdx)] = upCursor;
        }

        float downCursor = activeTopY + activeH + lineGap;
        for (int i = activeIdx + 1; i <= endIdx; ++i) {
            lineTopY[static_cast<std::size_t>(i - startIdx)] = downCursor;
            auto it = lineLayoutCache.find(i);
            const float h = (it != lineLayoutCache.end() && it->second.layout.IsValid())
                ? std::max(14.0f, it->second.layout.GetMeasuredSize().y)
                : activeH;
            downCursor += (h + lineGap);
        }

        for (int i = startIdx; i <= endIdx; ++i) {
            if (isCompactTwoLine && i < activeIdx) {
                continue;
            }
            auto it = lineLayoutCache.find(i);
            if (it == lineLayoutCache.end() || !it->second.layout.IsValid()) {
                continue;
            }
            const float y = lineTopY[static_cast<std::size_t>(i - startIdx)];
            const float h = it->second.layout.GetMeasuredSize().y;
            if (y + h < contentRect.y - 12.0f || y > contentRect.y + contentRect.height + 12.0f) {
                continue;
            }

            if (i == activeIdx) {
                const float fadeIn = (visualSettings.transitionMode == core::TransitionMode::Crossfade)
                    ? EaseOutCubic(anim.crossfadeProgress)
                    : 1.0f;
                karaokeRenderer.DrawActiveLine(
                    d2dContext.Get(),
                    textEngine,
                    it->second.layout,
                    lyricsDoc.lines[static_cast<std::size_t>(i)],
                    it->second.wordRanges,
                    core::Vec2{contentRect.x, y},
                    anim.effectivePositionMs,
                    visualSettings,
                    colors,
                    fadeIn);

                if (visualSettings.activePreset == core::PresetId::Editorial) {
                    cardBackdrop.DrawEditorialAccentBar(
                        d2dContext.Get(),
                        core::RectF{contentRect.x, y, contentRect.width, h},
                        colors.highlight,
                        fadeIn);
                }
            } else {
                const int dist = std::abs(i - activeIdx);
                const float distFade = (dist == 1) ? 0.90f : (dist == 2 ? 0.58f : 0.35f);
                textEngine.DrawTextLayout(
                    d2dContext.Get(),
                    it->second.layout,
                    core::Vec2{contentRect.x, y},
                    colors.inactive,
                    shadow,
                    distFade);
            }
        }

        d2dContext->PopAxisAlignedClip();
    }

    void DrawSceneContents(
        const FrameAnimationState& anim,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        const core::Vec2 logical = GetLogicalSizeDip();
        const float cardMargin = (visualSettings.card.backdrop != core::CardBackdropStyle::None) ? 2.0f : 0.0f;
        const core::RectF cardBounds{
            cardMargin,
            cardMargin,
            std::max(1.0f, logical.x - cardMargin * 2.0f),
            std::max(1.0f, logical.y - cardMargin * 2.0f)
        };

        d2dContext->SetTransform(GetOrientationMatrix());

        const core::RectF contentRect = cardBackdrop.DrawCard(
            d2dContext.Get(),
            cardBounds,
            visualSettings,
            colors.highlight);

        const bool noTrack = idlePreview || (trackContext.title.empty() && trackContext.artist.empty());
        if (noTrack) {
            if (idlePrimaryLayout.IsValid()) {
                const float h = idlePrimaryLayout.GetMeasuredSize().y;
                const float y = contentRect.y + (contentRect.height - h) * 0.5f;
                textEngine.DrawTextLayout(
                    d2dContext.Get(),
                    idlePrimaryLayout,
                    core::Vec2{contentRect.x, y},
                    colors.active,
                    shadow,
                    0.92f);
            }
            return;
        }

        if (lyricsDoc.lines.empty()) {
            if (noLyricsTitleLayout.IsValid()) {
                const float titleH = noLyricsTitleLayout.GetMeasuredSize().y;
                const float subH = noLyricsSubLayout.IsValid() ? noLyricsSubLayout.GetMeasuredSize().y : 0.0f;
                const float totalH = titleH + (subH > 0.0f ? (subH + 6.0f) : 0.0f);
                const float startY = contentRect.y + (contentRect.height - totalH) * 0.5f;
                textEngine.DrawTextLayout(
                    d2dContext.Get(),
                    noLyricsTitleLayout,
                    core::Vec2{contentRect.x, startY},
                    colors.active,
                    shadow,
                    0.96f);
                if (noLyricsSubLayout.IsValid()) {
                    textEngine.DrawTextLayout(
                        d2dContext.Get(),
                        noLyricsSubLayout,
                        core::Vec2{contentRect.x, startY + titleH + 6.0f},
                        colors.inactive,
                        shadow,
                        0.85f);
                }
            }
            return;
        }

        if (anim.isEstimatedScroll) {
            DrawEstimatedScrollBlock(anim, contentRect, colors, shadow);
            return;
        }

        if (anim.inInstrumentalGap) {
            DrawBreathingDots(anim, contentRect, colors, shadow);
            return;
        }

        DrawSyncedLyrics(anim, contentRect, colors, shadow);
    }
};

D2DWindowRenderer::D2DWindowRenderer()
    : impl_(std::make_unique<Impl>()) {}

D2DWindowRenderer::~D2DWindowRenderer() {
    Shutdown();
}

core::Result<void> D2DWindowRenderer::Initialize(
    core::NativeWindowHandle hwnd,
    std::uint32_t width,
    std::uint32_t height,
    float dpiScale) {
    impl_->hwnd = reinterpret_cast<HWND>(hwnd);
    impl_->pixelWidth = std::max<std::uint32_t>(1, width);
    impl_->pixelHeight = std::max<std::uint32_t>(1, height);
    impl_->dpiScale = std::max(0.5f, dpiScale);

    auto res = impl_->CreateDeviceIndependentResources();
    if (!res.ok()) {
        return res;
    }
    return impl_->CreateDeviceDependentResources();
}

void D2DWindowRenderer::Shutdown() {
    if (impl_) {
        impl_->ReleaseDeviceDependentResources();
        impl_->perspectiveWarp.Shutdown();
        impl_->textEngine.Shutdown();
        impl_->dwriteFactory.Reset();
        impl_->d2dFactory.Reset();
        impl_->hwnd = nullptr;
    }
}

core::Result<void> D2DWindowRenderer::Resize(std::uint32_t width, std::uint32_t height, float dpiScale) {
    impl_->pixelWidth = std::max<std::uint32_t>(1, width);
    impl_->pixelHeight = std::max<std::uint32_t>(1, height);
    impl_->dpiScale = std::max(0.5f, dpiScale);
    impl_->InvalidateLayoutCache();

    if (!impl_->swapChain || !impl_->d2dContext) {
        return core::Result<void>::Ok();
    }

    impl_->d2dContext->SetTarget(nullptr);
    impl_->targetBitmap.Reset();

    const HRESULT hr = impl_->swapChain->ResizeBuffers(
        0,
        impl_->pixelWidth,
        impl_->pixelHeight,
        DXGI_FORMAT_UNKNOWN,
        0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        core::Logger::LogHr(core::LogLevel::Warn, "Render", "ResizeBuffers device lost", hr);
        return impl_->CreateDeviceDependentResources();
    }
    if (FAILED(hr)) {
        core::Logger::LogHr(core::LogLevel::Error, "Render", "swapChain->ResizeBuffers", hr);
        return core::Result<void>::Err(core::ErrorCode::Win32Failure, "ResizeBuffers failed", hr);
    }

    return impl_->CreateSwapChainTarget();
}

void D2DWindowRenderer::SetVisualSettings(const core::VisualSettings& settings) {
    impl_->visualSettings = settings;
    impl_->textEngine.Configure(settings.typography);
    impl_->animationEngine.SetVisualSettings(settings);
    impl_->InvalidateLayoutCache();
}

void D2DWindowRenderer::SetTrackContext(const core::MediaTrackInfo& track) {
    impl_->trackContext = track;
    impl_->idlePreview = track.title.empty() && track.artist.empty();
    impl_->cardBackdrop.SetTrackContext(track);
    impl_->animationEngine.SetTrackDurationMs(track.durationMs);
    impl_->InvalidateLayoutCache();
}

void D2DWindowRenderer::SetLyricsDocument(const core::LyricsDocument& document) {
    impl_->lyricsDoc = document;
    impl_->animationEngine.SetLyricsDocument(document);
    impl_->InvalidateLayoutCache();
}

void D2DWindowRenderer::UpdatePlaybackClock(std::int64_t positionMs, core::PlaybackStatus status) {
    impl_->positionMs = positionMs;
    impl_->playbackStatus = status;
    impl_->animationEngine.UpdatePlaybackClock(positionMs, status);
}

void D2DWindowRenderer::SetIdlePreview(bool active) {
    impl_->idlePreview = active;
    impl_->InvalidateLayoutCache();
}

void D2DWindowRenderer::SetWarpEditMode(bool active) {
    impl_->perspectiveWarp.SetWarpEditMode(active, impl_->visualSettings.warp);
}

int D2DWindowRenderer::HitTestWarpCorner(core::Vec2 point) const {
    return impl_->perspectiveWarp.HitTestWarpCorner(
        point, impl_->GetViewportDip(), impl_->visualSettings.warp);
}

void D2DWindowRenderer::DragWarpCorner(int cornerIndex, core::Vec2 point) {
    impl_->perspectiveWarp.DragWarpCorner(
        cornerIndex, point, impl_->GetViewportDip(), impl_->visualSettings.warp);
}

void D2DWindowRenderer::EndWarpCornerDrag() {
    impl_->perspectiveWarp.EndCornerDrag();
}

int D2DWindowRenderer::HitTestWarpHudButton(core::Vec2 point) const {
    return static_cast<int>(impl_->perspectiveWarp.HitTestHudButton(
        point, impl_->GetViewportDip(), impl_->visualSettings.warp));
}

void D2DWindowRenderer::ResetWarpFlat() {
    PerspectiveWarp::ResetFlat(impl_->visualSettings.warp);
}

void D2DWindowRenderer::SnapWarpEdges() {
    PerspectiveWarp::SnapEdges(impl_->visualSettings.warp);
}

void D2DWindowRenderer::CancelWarpEdit() {
    impl_->visualSettings.warp = impl_->perspectiveWarp.GetSnapshotBeforeEdit();
    impl_->perspectiveWarp.SetWarpEditMode(false, impl_->visualSettings.warp);
}

const core::VisualSettings& D2DWindowRenderer::GetVisualSettings() const noexcept {
    return impl_->visualSettings;
}

core::Result<void> D2DWindowRenderer::RenderFrame() {
    if (!impl_->d2dContext || !impl_->swapChain) {
        return core::Result<void>::Err(core::ErrorCode::Win32Failure, "Renderer not initialized");
    }

    impl_->animationEngine.AdvanceFrame();
    const FrameAnimationState animState = impl_->animationEngine.GetFrameState();
    const EffectiveTypographyColors colors = TextLayoutEngine::ResolveColors(
        impl_->visualSettings.typography, impl_->trackContext);
    const core::ShadowSettings effectiveShadow = impl_->GetEffectiveShadow();

    const core::Vec2 logical = impl_->GetLogicalSizeDip();
    const float cardMargin = (impl_->visualSettings.card.backdrop != core::CardBackdropStyle::None) ? 2.0f : 0.0f;
    const core::RectF cardBounds{
        cardMargin,
        cardMargin,
        std::max(1.0f, logical.x - cardMargin * 2.0f),
        std::max(1.0f, logical.y - cardMargin * 2.0f)
    };
    const core::RectF contentRect = impl_->EstimateContentRect(cardBounds);

    // Pre-bake DirectWrite layouts, shadow command lists, and SoftGlow command lists BEFORE BeginDraw.
    impl_->PrepareSceneLayouts(animState, colors, effectiveShadow, contentRect);

    const core::Vec2 viewportDip = impl_->GetViewportDip();
    const bool useWarp = PerspectiveWarp::ShouldApplyWarp(
        impl_->visualSettings.warp, impl_->perspectiveWarp.IsWarpEditMode());

    if (useWarp && impl_->perspectiveWarp.BeginSceneCapture(impl_->d2dContext.Get(), viewportDip)) {
        impl_->d2dContext->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        impl_->DrawSceneContents(animState, colors, effectiveShadow);
        impl_->perspectiveWarp.EndSceneCapture(impl_->d2dContext.Get());

        impl_->d2dContext->SetTarget(impl_->targetBitmap.Get());
        impl_->d2dContext->BeginDraw();
        impl_->d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
        impl_->d2dContext->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        impl_->perspectiveWarp.DrawWarpedScene(
            impl_->d2dContext.Get(), viewportDip, impl_->visualSettings.warp);
        impl_->perspectiveWarp.DrawAlignmentHud(
            impl_->d2dContext.Get(), viewportDip, impl_->visualSettings.warp, colors.highlight);
    } else {
        impl_->d2dContext->SetTarget(impl_->targetBitmap.Get());
        impl_->d2dContext->BeginDraw();
        impl_->d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
        impl_->d2dContext->Clear(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.0f));
        impl_->DrawSceneContents(animState, colors, effectiveShadow);
        impl_->d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
    }

    HRESULT hr = impl_->d2dContext->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        core::Logger::LogHr(core::LogLevel::Warn, "Render", "EndDraw D2DERR_RECREATE_TARGET", hr);
        return impl_->CreateDeviceDependentResources();
    }
    if (FAILED(hr)) {
        core::Logger::LogHr(core::LogLevel::Error, "Render", "d2dContext->EndDraw", hr);
        return core::Result<void>::Err(core::ErrorCode::Win32Failure, "EndDraw failed", hr);
    }

    hr = impl_->swapChain->Present(1, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        core::Logger::LogHr(core::LogLevel::Warn, "Render", "Present device lost", hr);
        return impl_->CreateDeviceDependentResources();
    }
    if (FAILED(hr)) {
        core::Logger::LogHr(core::LogLevel::Error, "Render", "swapChain->Present", hr);
        return core::Result<void>::Err(core::ErrorCode::Win32Failure, "Present failed", hr);
    }

    return core::Result<void>::Ok();
}

bool D2DWindowRenderer::NeedsContinuousAnimation() const {
    return impl_->animationEngine.NeedsContinuousAnimation() ||
           impl_->perspectiveWarp.IsDraggingCorner();
}

std::int64_t D2DWindowRenderer::GetNextWakeDelayMs() const {
    if (impl_->perspectiveWarp.IsDraggingCorner()) {
        return 16;
    }
    return impl_->animationEngine.GetNextWakeDelayMs();
}

} // namespace lyrx::render
