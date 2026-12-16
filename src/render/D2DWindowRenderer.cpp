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
#include <d2d1effects.h>
#include <d3d11_1.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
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

float EaseOutBack(float t) {
    const float u = std::clamp(t, 0.0f, 1.0f) - 1.0f;
    constexpr float c1 = 1.70158f;
    constexpr float c3 = c1 + 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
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
    ComPtr<ID2D1Effect> blurTransitionEffect;
    ComPtr<ID2D1CommandList> blurPrevCmdList;
    ComPtr<ID2D1CommandList> blurCurrCmdList;
    bool hasBlurPrev = false;
    bool hasBlurCurr = false;

    // Plain-text line vertical spans for click Re-Anchor hit-testing
    struct PlainLineSpan {
        float topDip = 0.0f;
        float bottomDip = 0.0f;
    };
    std::vector<PlainLineSpan> lastPlainLineSpans;

    // Smooth overlay fade state (for Auto-Hide When Paused)
    float overlayOpacity = 1.0f;
    float targetOverlayOpacity = 1.0f;
    std::chrono::steady_clock::time_point lastFadeTick{};
    bool hasLastFadeTick = false;
    std::function<void()> onFadedOutCallback;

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
        blurPrevCmdList.Reset();
        blurCurrCmdList.Reset();
        blurTransitionEffect.Reset();
        hasBlurPrev = false;
        hasBlurCurr = false;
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
        if (FAILED(d2dContext->CreateEffect(
                CLSID_D2D1GaussianBlur,
                blurTransitionEffect.ReleaseAndGetAddressOf()))) {
            blurTransitionEffect.Reset();
        }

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
        const bool hasArt =
            visualSettings.card.showAlbumArt &&
            trackContext.thumbnail.has_value() &&
            trackContext.thumbnail->width > 0 &&
            trackContext.thumbnail->height > 0;
        core::RectF content{};
        CardBackdrop::ComputeLayout(cardBounds, visualSettings, hasArt, content, nullptr);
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
                    "Playing \u2014 Waiting for synced lyrics",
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
                const std::string tagText = std::abs(lyricsDoc.scrollSpeedMultiplier - 1.0f) > 0.02f
                    ? std::format("Estimated \u2022 {:.2g}x", lyricsDoc.scrollSpeedMultiplier)
                    : std::string("Estimated scroll");
                estimatedTagLayout = textEngine.CreateLayout(
                    tagText,
                    150.0f,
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

        // Pre-bake BlurFade command lists before BeginDraw() so GPU Gaussian blur renders cleanly.
        hasBlurPrev = false;
        hasBlurCurr = false;
        if (visualSettings.transitionMode == core::TransitionMode::BlurFade &&
            anim.transitionProgress < 0.999f &&
            blurTransitionEffect &&
            d2dContext) {
            const core::Vec2 logical = GetLogicalSizeDip();
            auto bakeLine = [&](int lineIdx, const core::ColorRgba& col, ComPtr<ID2D1CommandList>& outCmd) -> bool {
                auto it = lineLayoutCache.find(lineIdx);
                if (it == lineLayoutCache.end() || !it->second.layout.IsValid()) {
                    return false;
                }
                if (FAILED(d2dContext->CreateCommandList(outCmd.ReleaseAndGetAddressOf()))) {
                    return false;
                }
                d2dContext->SetTarget(outCmd.Get());
                d2dContext->BeginDraw();
                d2dContext->SetTransform(D2D1::Matrix3x2F::Identity());
                d2dContext->Clear(D2D1::ColorF(0, 0, 0, 0));
                if (lineIdx == activeIdx) {
                    karaokeRenderer.DrawActiveLine(
                        d2dContext.Get(),
                        textEngine,
                        it->second.layout,
                        lyricsDoc.lines[static_cast<std::size_t>(lineIdx)],
                        it->second.wordRanges,
                        core::Vec2{0.0f, 0.0f},
                        anim.effectivePositionMs,
                        visualSettings,
                        colors,
                        1.0f);
                } else {
                    textEngine.DrawTextLayout(
                        d2dContext.Get(),
                        it->second.layout,
                        core::Vec2{0.0f, 0.0f},
                        col,
                        shadow,
                        1.0f);
                }
                const HRESULT hr = d2dContext->EndDraw();
                d2dContext->SetTarget(targetBitmap.Get());
                if (FAILED(hr) || FAILED(outCmd->Close())) {
                    outCmd.Reset();
                    return false;
                }
                return true;
            };
            (void)logical;
            if (anim.previousLineIndex >= 0 && anim.previousLineIndex < totalLines) {
                hasBlurPrev = bakeLine(anim.previousLineIndex, colors.active, blurPrevCmdList);
            }
            hasBlurCurr = bakeLine(activeIdx, colors.active, blurCurrCmdList);
        }
    }

    void DrawVectorMusicNote(
        float cx,
        float cy,
        float scale,
        const core::ColorRgba& color,
        const core::ShadowSettings& shadow,
        float alpha) {
        if (!utilBrush || alpha <= 0.01f) {
            return;
        }

        const float shadowRad = shadow.angleDeg * (kPi / 180.0f);
        const float sdx = std::cos(shadowRad) * shadow.offsetPx;
        const float sdy = std::sin(shadowRad) * shadow.offsetPx;

        auto drawNotePass = [&](float ox, float oy, const D2D1_COLOR_F& col) {
            utilBrush->SetColor(col);

            const float headRx = 4.2f * scale;
            const float headRy = 3.1f * scale;
            const float lx = ox + cx - 6.0f * scale;
            const float ly = oy + cy + 5.5f * scale;
            const float rx = ox + cx + 5.5f * scale;
            const float ry = oy + cy + 3.5f * scale;

            // Left & right slightly tilted note heads
            const D2D1_MATRIX_3X2_F savedTransform = [&]() {
                D2D1_MATRIX_3X2_F m{};
                d2dContext->GetTransform(&m);
                return m;
            }();

            d2dContext->SetTransform(D2D1::Matrix3x2F::Rotation(-18.0f, D2D1::Point2F(lx, ly)) * savedTransform);
            d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(lx, ly), headRx, headRy), utilBrush.Get());
            d2dContext->SetTransform(D2D1::Matrix3x2F::Rotation(-18.0f, D2D1::Point2F(rx, ry)) * savedTransform);
            d2dContext->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rx, ry), headRx, headRy), utilBrush.Get());
            d2dContext->SetTransform(savedTransform);

            // Vertical stems
            const float stemW = std::max(1.8f, 2.1f * scale);
            const float lStemX = lx + headRx * 0.72f;
            const float lTopY = ly - 15.0f * scale;
            const float rStemX = rx + headRx * 0.72f;
            const float rTopY = ry - 15.5f * scale;

            d2dContext->DrawLine(D2D1::Point2F(lStemX, ly), D2D1::Point2F(lStemX, lTopY), utilBrush.Get(), stemW);
            d2dContext->DrawLine(D2D1::Point2F(rStemX, ry), D2D1::Point2F(rStemX, rTopY), utilBrush.Get(), stemW);

            // Top slanted beam
            const float beamW = std::max(2.8f, 3.6f * scale);
            d2dContext->DrawLine(
                D2D1::Point2F(lStemX - stemW * 0.5f, lTopY + beamW * 0.45f),
                D2D1::Point2F(rStemX + stemW * 0.5f, rTopY + beamW * 0.45f),
                utilBrush.Get(),
                beamW);
        };

        if (shadow.enabled && shadow.opacity > 0.01f) {
            drawNotePass(sdx, sdy, D2D1::ColorF(0.0f, 0.0f, 0.0f, shadow.opacity * alpha * 0.70f));
        }
        drawNotePass(0.0f, 0.0f, ToD2DColor(color, alpha));
    }

    void DrawGapIndicator(
        const FrameAnimationState& anim,
        const core::RectF& contentRect,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        const core::GapIndicatorStyle style = visualSettings.gapIndicatorStyle;
        if (style == core::GapIndicatorStyle::Hidden || !utilBrush) {
            return;
        }

        const float cx = contentRect.x + contentRect.width * 0.5f;
        const float cy = contentRect.y + contentRect.height * 0.5f;
        const float pulseWave = 0.5f + 0.5f * std::sin(anim.pulsePhase * 2.4f);

        switch (style) {
        case core::GapIndicatorStyle::MusicIcon: {
            const float baseScale = std::clamp(visualSettings.typography.fontSize / 24.0f, 0.8f, 1.8f);
            const float animScale = baseScale * (0.94f + 0.10f * pulseWave);
            const float alpha = 0.68f + 0.30f * pulseWave;
            DrawVectorMusicNote(cx, cy, animScale, colors.highlight, shadow, alpha);
            break;
        }
        case core::GapIndicatorStyle::BreathingDots: {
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
            break;
        }
        case core::GapIndicatorStyle::MinimalEqualizer: {
            const float barW = 4.5f;
            const float barGap = 4.5f;
            const float maxBarH = std::clamp(contentRect.height * 0.42f, 14.0f, 28.0f);
            const float totalW = barW * 4.0f + barGap * 3.0f;
            const float startX = cx - totalW * 0.5f;

            for (int i = 0; i < 4; ++i) {
                const float level = anim.equalizerBars[static_cast<std::size_t>(i)];
                const float h = std::max(4.5f, maxBarH * level);
                const float x0 = startX + static_cast<float>(i) * (barW + barGap);
                const float y0 = cy - h * 0.5f;
                utilBrush->SetColor(ToD2DColor(colors.highlight, 0.72f + 0.28f * level));
                d2dContext->FillRoundedRectangle(
                    D2D1::RoundedRect(D2D1::RectF(x0, y0, x0 + barW, y0 + h), barW * 0.5f, barW * 0.5f),
                    utilBrush.Get());
            }
            break;
        }
        case core::GapIndicatorStyle::TrackInfo: {
            if (noLyricsTitleLayout.IsValid()) {
                const float h = noLyricsTitleLayout.GetMeasuredSize().y;
                textEngine.DrawTextLayout(
                    d2dContext.Get(),
                    noLyricsTitleLayout,
                    core::Vec2{contentRect.x, cy - h * 0.5f},
                    colors.active,
                    shadow,
                    0.85f);
            } else {
                const std::string heading = trackContext.artist.empty()
                    ? trackContext.title
                    : (trackContext.artist + " \u2014 " + trackContext.title);
                auto tmp = textEngine.CreateLayout(heading, contentRect.width, contentRect.height, 0.85f, std::nullopt, true);
                if (tmp.IsValid()) {
                    const float h = tmp.GetMeasuredSize().y;
                    textEngine.DrawTextLayout(
                        d2dContext.Get(), tmp, core::Vec2{contentRect.x, cy - h * 0.5f}, colors.active, shadow, 0.85f);
                }
            }
            break;
        }
        case core::GapIndicatorStyle::Hidden:
            break;
        }
    }

    void DrawEstimatedScrollBlock(
        const FrameAnimationState& anim,
        const core::RectF& contentRect,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        if (plainLineCache.empty()) {
            lastPlainLineSpans.clear();
            return;
        }

        const float baseGap = std::clamp(visualSettings.typography.fontSize * 0.35f, 6.0f, 16.0f);
        const float stanzaExtraGap = baseGap * 1.15f;
        const std::size_t n = plainLineCache.size();

        std::vector<float> lineHeights(n, 0.0f);
        std::vector<float> lineOffsets(n, 0.0f);
        float cursor = 0.0f;
        for (std::size_t i = 0; i < n; ++i) {
            if (i > 0) {
                cursor += baseGap;
                if (i < lyricsDoc.lines.size() && lyricsDoc.lines[i].hasStanzaBreakBefore) {
                    cursor += stanzaExtraGap;
                }
            }
            lineOffsets[i] = cursor;
            const float h = std::max(14.0f, plainLineCache[i].GetMeasuredSize().y);
            lineHeights[i] = h;
            cursor += h;
        }

        const int curIdx = std::clamp(anim.estimatedCurrentLineIndex, 0, static_cast<int>(n) - 1);
        const float curLineTop = lineOffsets[static_cast<std::size_t>(curIdx)];
        const float curLineH = lineHeights[static_cast<std::size_t>(curIdx)];
        const float nextStep = (curIdx + 1 < static_cast<int>(n))
                                   ? (lineOffsets[static_cast<std::size_t>(curIdx + 1)] - curLineTop)
                                   : curLineH;
        const float activeScrollCenter = curLineTop + curLineH * 0.5f + anim.estimatedLineFraction * nextStep;

        const float focusCenterY = contentRect.y + contentRect.height * 0.44f;
        float cursorY = focusCenterY - activeScrollCenter;
        // Clamp so top doesn't start absurdly low on line 0 when tall block fits
        const float minTopY = contentRect.y + contentRect.height * 0.15f - std::max(0.0f, cursor - contentRect.height * 0.70f);
        const float maxTopY = contentRect.y + contentRect.height * 0.35f;
        cursorY = std::clamp(cursorY, std::min(minTopY, maxTopY), maxTopY);

        lastPlainLineSpans.resize(n);

        d2dContext->PushAxisAlignedClip(
            D2D1::RectF(
                contentRect.x - 4.0f,
                contentRect.y,
                contentRect.x + contentRect.width + 4.0f,
                contentRect.y + contentRect.height),
            D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        for (std::size_t i = 0; i < n; ++i) {
            const float lineY = cursorY + lineOffsets[i];
            const float h = lineHeights[i];
            lastPlainLineSpans[i] = PlainLineSpan{lineY, lineY + h};

            if (lineY + h >= contentRect.y && lineY <= contentRect.y + contentRect.height) {
                const float lineCenterY = lineY + h * 0.5f;
                const float distNorm = std::clamp(
                    std::abs(lineCenterY - focusCenterY) / std::max(1.0f, contentRect.height * 0.55f),
                    0.0f,
                    1.0f);
                const bool isCurrent = (static_cast<int>(i) == curIdx);
                const float alpha = isCurrent ? 1.0f : (0.86f - 0.46f * distNorm);
                textEngine.DrawTextLayout(
                    d2dContext.Get(),
                    plainLineCache[i],
                    core::Vec2{contentRect.x, lineY},
                    isCurrent ? colors.active : colors.inactive,
                    shadow,
                    alpha);
            }
        }

        d2dContext->PopAxisAlignedClip();

        if (estimatedTagLayout.IsValid() && utilBrush) {
            const core::Vec2 tagSize = estimatedTagLayout.GetMeasuredSize();
            const float pillW = std::clamp(tagSize.x + 14.0f, 96.0f, 152.0f);
            const float pillH = 18.0f;
            const float pillX = contentRect.x + contentRect.width - pillW;
            const float pillY = contentRect.y + contentRect.height - pillH;
            utilBrush->SetColor(D2D1::ColorF(0.08f, 0.09f, 0.12f, 0.58f));
            d2dContext->FillRoundedRectangle(
                D2D1::RoundedRect(D2D1::RectF(pillX, pillY, pillX + pillW, pillY + pillH), 9.0f, 9.0f),
                utilBrush.Get());

            const core::ColorRgba mutedTagColor{colors.inactive.r, colors.inactive.g, colors.inactive.b, 0.78f};
            const core::ShadowSettings noShadow{false};
            textEngine.DrawTextLayout(
                d2dContext.Get(),
                estimatedTagLayout,
                core::Vec2{pillX + pillW - 157.0f, pillY + 1.5f},
                mutedTagColor,
                noShadow,
                1.0f);
        }
    }

    void DrawTransitionedActiveLine(
        const FrameAnimationState& anim,
        int activeIdx,
        const CachedLineEntry& entry,
        core::Vec2 origin,
        float lineWidth,
        float lineHeight,
        const EffectiveTypographyColors& colors,
        const core::ShadowSettings& shadow) {
        const float t = anim.transitionProgress;
        const auto mode = visualSettings.transitionMode;

        if (mode == core::TransitionMode::BlurFade && t < 0.999f && blurTransitionEffect && hasBlurCurr && blurCurrCmdList) {
            const float ease = EaseOutCubic(t);
            const float blurSigma = (1.0f - ease) * 10.0f;
            if (blurSigma > 0.35f) {
                blurTransitionEffect->SetInput(0, blurCurrCmdList.Get());
                blurTransitionEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurSigma);
                blurTransitionEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
                d2dContext->DrawImage(blurTransitionEffect.Get(), D2D1::Point2F(origin.x, origin.y));
            } else {
                karaokeRenderer.DrawActiveLine(
                    d2dContext.Get(), textEngine, entry.layout,
                    lyricsDoc.lines[static_cast<std::size_t>(activeIdx)], entry.wordRanges,
                    origin, anim.effectivePositionMs, visualSettings, colors, ease);
            }
            return;
        }

        if (mode == core::TransitionMode::ScalePop && t < 0.999f) {
            const float scale = 0.88f + 0.12f * EaseOutBack(t);
            const float alpha = EaseOutCubic(t);
            const D2D1_POINT_2F pivot = D2D1::Point2F(origin.x + lineWidth * 0.5f, origin.y + lineHeight * 0.5f);
            D2D1_MATRIX_3X2_F saved{};
            d2dContext->GetTransform(&saved);
            d2dContext->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale, pivot) * saved);
            karaokeRenderer.DrawActiveLine(
                d2dContext.Get(), textEngine, entry.layout,
                lyricsDoc.lines[static_cast<std::size_t>(activeIdx)], entry.wordRanges,
                origin, anim.effectivePositionMs, visualSettings, colors, alpha);
            d2dContext->SetTransform(saved);
            return;
        }

        if (mode == core::TransitionMode::HorizontalWipe && t < 0.999f) {
            const float revealW = std::max(1.0f, lineWidth * EaseOutCubic(t));
            d2dContext->PushAxisAlignedClip(
                D2D1::RectF(origin.x - 4.0f, origin.y - 6.0f, origin.x + revealW + 4.0f, origin.y + lineHeight + 6.0f),
                D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            karaokeRenderer.DrawActiveLine(
                d2dContext.Get(), textEngine, entry.layout,
                lyricsDoc.lines[static_cast<std::size_t>(activeIdx)], entry.wordRanges,
                origin, anim.effectivePositionMs, visualSettings, colors, 1.0f);
            d2dContext->PopAxisAlignedClip();
            return;
        }

        const float fadeAlpha = (mode == core::TransitionMode::Crossfade || mode == core::TransitionMode::BlurFade)
                                    ? EaseOutCubic(t)
                                    : 1.0f;
        (void)shadow;
        karaokeRenderer.DrawActiveLine(
            d2dContext.Get(), textEngine, entry.layout,
            lyricsDoc.lines[static_cast<std::size_t>(activeIdx)], entry.wordRanges,
            origin, anim.effectivePositionMs, visualSettings, colors, fadeAlpha);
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

        const bool isSlideMode =
            visualSettings.transitionMode == core::TransitionMode::VerticalSlide ||
            visualSettings.transitionMode == core::TransitionMode::SpringBounce;
        const bool isOverlayFadeMode =
            visualSettings.transitionMode == core::TransitionMode::Crossfade ||
            visualSettings.transitionMode == core::TransitionMode::BlurFade;

        if (visibleCount == 1) {
            auto activeIt = lineLayoutCache.find(activeIdx);
            if (activeIt != lineLayoutCache.end() && activeIt->second.layout.IsValid()) {
                const float h = activeIt->second.layout.GetMeasuredSize().y;
                const float centerY = contentRect.y + (contentRect.height - h) * 0.5f;

                if (isOverlayFadeMode && anim.transitionProgress < 1.0f &&
                    anim.previousLineIndex >= 0 && anim.previousLineIndex < totalLines) {
                    const float easeIn = EaseOutCubic(anim.transitionProgress);
                    const float easeOut = 1.0f - easeIn;

                    auto prevIt = lineLayoutCache.find(anim.previousLineIndex);
                    if (prevIt != lineLayoutCache.end() && prevIt->second.layout.IsValid()) {
                        const float ph = prevIt->second.layout.GetMeasuredSize().y;
                        const float prevY = contentRect.y + (contentRect.height - ph) * 0.5f;
                        if (visualSettings.transitionMode == core::TransitionMode::BlurFade &&
                            blurTransitionEffect && hasBlurPrev && blurPrevCmdList && easeOut > 0.05f) {
                            const float outSigma = easeIn * 10.0f;
                            blurTransitionEffect->SetInput(0, blurPrevCmdList.Get());
                            blurTransitionEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, outSigma);
                            blurTransitionEffect->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
                            d2dContext->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), easeOut), nullptr);
                            d2dContext->DrawImage(blurTransitionEffect.Get(), D2D1::Point2F(contentRect.x, prevY));
                            d2dContext->PopLayer();
                        } else {
                            textEngine.DrawTextLayout(
                                d2dContext.Get(),
                                prevIt->second.layout,
                                core::Vec2{contentRect.x, prevY},
                                colors.active,
                                shadow,
                                easeOut);
                        }
                    }

                    DrawTransitionedActiveLine(
                        anim, activeIdx, activeIt->second,
                        core::Vec2{contentRect.x, centerY}, contentRect.width, h, colors, shadow);
                } else {
                    const float slideShift = isSlideMode
                        ? (static_cast<float>(activeIdx) - anim.scrollLinePosition) * (h + lineGap)
                        : 0.0f;

                    DrawTransitionedActiveLine(
                        anim, activeIdx, activeIt->second,
                        core::Vec2{contentRect.x, centerY - slideShift}, contentRect.width, h, colors, shadow);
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

        const float scrollIdx = isSlideMode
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
                DrawTransitionedActiveLine(
                    anim, i, it->second,
                    core::Vec2{contentRect.x, y}, contentRect.width, h, colors, shadow);

                if (visualSettings.activePreset == core::PresetId::Editorial) {
                    const float barAlpha = isOverlayFadeMode ? EaseOutCubic(anim.transitionProgress) : 1.0f;
                    cardBackdrop.DrawEditorialAccentBar(
                        d2dContext.Get(),
                        core::RectF{contentRect.x, y, contentRect.width, h},
                        colors.highlight,
                        barAlpha);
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
        if (overlayOpacity <= 0.005f) {
            return;
        }
        const bool useFadeLayer = (overlayOpacity < 0.995f);
        if (useFadeLayer) {
            d2dContext->PushLayer(
                D2D1::LayerParameters1(
                    D2D1::InfiniteRect(),
                    nullptr,
                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                    D2D1::IdentityMatrix(),
                    overlayOpacity),
                nullptr);
        }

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
            if (useFadeLayer) {
                d2dContext->PopLayer();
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
            if (useFadeLayer) {
                d2dContext->PopLayer();
            }
            return;
        }

        if (anim.isEstimatedScroll) {
            DrawEstimatedScrollBlock(anim, contentRect, colors, shadow);
            if (useFadeLayer) {
                d2dContext->PopLayer();
            }
            return;
        }

        if (anim.inInstrumentalGap) {
            DrawGapIndicator(anim, contentRect, colors, shadow);
            if (useFadeLayer) {
                d2dContext->PopLayer();
            }
            return;
        }

        DrawSyncedLyrics(anim, contentRect, colors, shadow);
        if (useFadeLayer) {
            d2dContext->PopLayer();
        }
    }

    void AdvanceOverlayFade() {
        const auto now = std::chrono::steady_clock::now();
        float dt = 1.0f / 60.0f;
        if (hasLastFadeTick) {
            dt = std::clamp(std::chrono::duration<float>(now - lastFadeTick).count(), 0.001f, 0.05f);
        }
        lastFadeTick = now;
        hasLastFadeTick = true;

        const float diff = targetOverlayOpacity - overlayOpacity;
        if (std::abs(diff) <= 0.015f) {
            overlayOpacity = targetOverlayOpacity;
            if (overlayOpacity <= 0.005f && onFadedOutCallback) {
                auto cb = std::move(onFadedOutCallback);
                onFadedOutCallback = nullptr;
                cb();
            }
            return;
        }

        const float speed = 4.5f; // ~220ms fade
        if (diff > 0.0f) {
            overlayOpacity = std::min(targetOverlayOpacity, overlayOpacity + speed * dt);
        } else {
            overlayOpacity = std::max(targetOverlayOpacity, overlayOpacity - speed * dt);
            if (overlayOpacity <= 0.005f && onFadedOutCallback) {
                auto cb = std::move(onFadedOutCallback);
                onFadedOutCallback = nullptr;
                cb();
            }
        }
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
    if (document.durationMs > 0 && impl_->trackContext.durationMs <= 0) {
        impl_->animationEngine.SetTrackDurationMs(document.durationMs);
    }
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

    impl_->AdvanceOverlayFade();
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
    if (std::abs(impl_->targetOverlayOpacity - impl_->overlayOpacity) > 0.015f) {
        return true;
    }
    return impl_->animationEngine.NeedsContinuousAnimation() ||
           impl_->perspectiveWarp.IsDraggingCorner();
}

std::int64_t D2DWindowRenderer::GetNextWakeDelayMs() const {
    if (std::abs(impl_->targetOverlayOpacity - impl_->overlayOpacity) > 0.015f) {
        return 16;
    }
    if (impl_->perspectiveWarp.IsDraggingCorner()) {
        return 16;
    }
    return impl_->animationEngine.GetNextWakeDelayMs();
}

bool D2DWindowRenderer::ReAnchorPlainAtPoint(core::Vec2 dipPoint) {
    if (!impl_->lyricsDoc.isEstimatedScroll || impl_->lastPlainLineSpans.empty()) {
        return false;
    }
    for (std::size_t i = 0; i < impl_->lastPlainLineSpans.size(); ++i) {
        const auto& span = impl_->lastPlainLineSpans[i];
        if (dipPoint.y >= span.topDip - 4.0f && dipPoint.y <= span.bottomDip + 4.0f) {
            impl_->animationEngine.ReAnchorPlainAtLine(static_cast<int>(i), impl_->positionMs);
            return true;
        }
    }
    return false;
}

void D2DWindowRenderer::NudgePlainAnchor(int deltaLines) {
    if (!impl_->lyricsDoc.isEstimatedScroll || impl_->lyricsDoc.lines.empty()) {
        return;
    }
    impl_->animationEngine.NudgePlainAnchor(deltaLines, impl_->positionMs);
}

void D2DWindowRenderer::SetFadeTarget(float targetOpacity, std::function<void()> onFadedOut) {
    impl_->targetOverlayOpacity = std::clamp(targetOpacity, 0.0f, 1.0f);
    impl_->onFadedOutCallback = std::move(onFadedOut);
    impl_->hasLastFadeTick = false;
    if (impl_->targetOverlayOpacity > 0.0f && impl_->overlayOpacity < 0.05f) {
        impl_->overlayOpacity = 0.05f;
    }
}

float D2DWindowRenderer::GetCurrentOverlayOpacity() const noexcept {
    return impl_->overlayOpacity;
}

} // namespace lyrx::render
