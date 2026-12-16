#include "ui/HoverOverlay.hpp"

#include "core/Logger.hpp"
#include "ui/FluentTheme.hpp"

#include <windows.h>
#include <d2d1_1.h>
#include <d2d1_1helper.h>
#include <d3d11_1.h>
#include <dcomp.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <string>

namespace lyrx::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kHoverWindowClass[] = L"LyrxHoverOverlayWindow";
constexpr UINT_PTR kFadeTimerId = 101;
constexpr UINT_PTR kLeaveGraceTimerId = 102;
constexpr UINT kFadeTickMs = 16;
constexpr UINT kLeaveGraceMs = 320;
constexpr float kPillWidthDip = 564.0f;
constexpr float kPillHeightDip = 44.0f;

enum class ButtonId : int {
    None = -1,
    Prev = 0,
    PlayPause = 1,
    Next = 2,
    OffsetMinus = 3,
    OffsetPlus = 4,
    TapSync = 5,
    AltLyrics = 6
};

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

D2D1_COLOR_F ToD2D(const core::ColorRgba& c, float alphaMult = 1.0f) {
    return D2D1::ColorF(c.r, c.g, c.b, std::clamp(c.a * alphaMult, 0.0f, 1.0f));
}

} // namespace

struct HoverOverlay::Impl {
    HWND ownerHwnd = nullptr;
    HWND hwnd = nullptr;
    Callbacks callbacks;

    bool enabled = true;
    bool clickThroughLocked = false;
    bool mainHovered = false;
    bool pillHovered = false;
    bool trackingMouseLeave = false;

    float dpiScale = 1.0f;
    float opacity = 0.0f;
    float targetOpacity = 0.0f;
    core::RectF ownerScreenRectPx{};

    core::MediaTrackInfo track;
    core::PlaybackStatus playbackStatus = core::PlaybackStatus::Stopped;
    std::int32_t offsetMs = 0;
    std::size_t alternateCount = 0;
    bool isPlainEstimated = false;
    float scrollSpeedMultiplier = 1.0f;

    ButtonId hoveredButton = ButtonId::None;
    ButtonId pressedButton = ButtonId::None;
    std::array<D2D1_RECT_F, 7> buttonRects{};

    FluentPalette palette;
    bool darkMode = true;

    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<IDWriteTextFormat> titleFormat;
    ComPtr<IDWriteTextFormat> chipFormat;
    ComPtr<IDWriteTextFormat> glyphFormat;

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

    void RefreshPalette() {
        darkMode = FluentTheme::IsSystemDarkMode();
        palette = FluentTheme::BuildPalette(darkMode);
    }

    bool CreateDeviceIndependentResources() {
        if (!d2dFactory) {
            if (FAILED(D2D1CreateFactory(
                    D2D1_FACTORY_TYPE_SINGLE_THREADED,
                    __uuidof(ID2D1Factory1),
                    nullptr,
                    reinterpret_cast<void**>(d2dFactory.ReleaseAndGetAddressOf())))) {
                return false;
            }
        }
        if (!dwriteFactory) {
            if (FAILED(DWriteCreateFactory(
                    DWRITE_FACTORY_TYPE_SHARED,
                    __uuidof(IDWriteFactory),
                    reinterpret_cast<IUnknown**>(dwriteFactory.ReleaseAndGetAddressOf())))) {
                return false;
            }
        }

        dwriteFactory->CreateTextFormat(
            L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            12.5f, L"", titleFormat.ReleaseAndGetAddressOf());
        if (titleFormat) {
            titleFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            titleFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            titleFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            ComPtr<IDWriteInlineObject> ellipsis;
            dwriteFactory->CreateEllipsisTrimmingSign(titleFormat.Get(), ellipsis.GetAddressOf());
            titleFormat->SetTrimming(&trimming, ellipsis.Get());
        }

        dwriteFactory->CreateTextFormat(
            L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            11.0f, L"", chipFormat.ReleaseAndGetAddressOf());
        if (chipFormat) {
            chipFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            chipFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            chipFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }

        dwriteFactory->CreateTextFormat(
            L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_REGULAR,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
            13.0f, L"", glyphFormat.ReleaseAndGetAddressOf());
        if (glyphFormat) {
            glyphFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            glyphFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        return true;
    }

    void ReleaseDeviceResources() {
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

    bool CreateSwapChainBitmap() {
        if (!swapChain || !d2dContext) {
            return false;
        }
        ComPtr<IDXGISurface> surface;
        if (FAILED(swapChain->GetBuffer(0, IID_PPV_ARGS(surface.GetAddressOf())))) {
            return false;
        }
        const float dpi = 96.0f * dpiScale;
        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            dpi, dpi);
        if (FAILED(d2dContext->CreateBitmapFromDxgiSurface(surface.Get(), &props, targetBitmap.ReleaseAndGetAddressOf()))) {
            return false;
        }
        d2dContext->SetTarget(targetBitmap.Get());
        d2dContext->SetDpi(dpi, dpi);
        return true;
    }

    bool CreateDeviceResources() {
        ReleaseDeviceResources();
        if (!hwnd) {
            return false;
        }

        const UINT pxW = std::max<UINT>(1, static_cast<UINT>(std::lround(kPillWidthDip * dpiScale)));
        const UINT pxH = std::max<UINT>(1, static_cast<UINT>(std::lround(kPillHeightDip * dpiScale)));

        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            d3dDevice.ReleaseAndGetAddressOf(), nullptr, d3dContext.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr,
                D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                d3dDevice.ReleaseAndGetAddressOf(), nullptr, d3dContext.ReleaseAndGetAddressOf());
        }
        if (FAILED(hr)) {
            return false;
        }

        if (FAILED(d3dDevice.As(&dxgiDevice))) {
            return false;
        }
        ComPtr<IDXGIAdapter> adapter;
        if (FAILED(dxgiDevice->GetAdapter(adapter.GetAddressOf())) ||
            FAILED(adapter->GetParent(IID_PPV_ARGS(dxgiFactory.GetAddressOf())))) {
            return false;
        }
        if (FAILED(d2dFactory->CreateDevice(dxgiDevice.Get(), d2dDevice.ReleaseAndGetAddressOf())) ||
            FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, d2dContext.ReleaseAndGetAddressOf()))) {
            return false;
        }

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = pxW;
        scDesc.Height = pxH;
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

        if (FAILED(dxgiFactory->CreateSwapChainForComposition(
                d3dDevice.Get(), &scDesc, nullptr, swapChain.ReleaseAndGetAddressOf()))) {
            return false;
        }
        if (FAILED(DCompositionCreateDevice(dxgiDevice.Get(), IID_PPV_ARGS(dcompDevice.GetAddressOf()))) ||
            FAILED(dcompDevice->CreateTargetForHwnd(hwnd, TRUE, dcompTarget.GetAddressOf())) ||
            FAILED(dcompDevice->CreateVisual(dcompVisual.GetAddressOf())) ||
            FAILED(dcompVisual->SetContent(swapChain.Get())) ||
            FAILED(dcompTarget->SetRoot(dcompVisual.Get())) ||
            FAILED(dcompDevice->Commit())) {
            return false;
        }

        if (!CreateSwapChainBitmap()) {
            return false;
        }
        d2dContext->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), utilBrush.ReleaseAndGetAddressOf());
        return true;
    }

    void ComputeButtonLayout() {
        // Right-aligned buttons inside kPillWidthDip x kPillHeightDip
        const float y0 = 7.0f;
        const float y1 = kPillHeightDip - 7.0f;
        float right = kPillWidthDip - 10.0f;

        const auto placeFromRight = [&](float w) -> D2D1_RECT_F {
            const float x1 = right;
            const float x0 = right - w;
            right = x0 - 4.0f;
            return D2D1::RectF(x0, y0, x1, y1);
        };

        buttonRects[static_cast<int>(ButtonId::AltLyrics)] = placeFromRight(68.0f);
        if (isPlainEstimated) {
            buttonRects[static_cast<int>(ButtonId::TapSync)] = placeFromRight(66.0f);
        } else {
            buttonRects[static_cast<int>(ButtonId::TapSync)] = D2D1::RectF(-1.0f, -1.0f, -1.0f, -1.0f);
        }
        buttonRects[static_cast<int>(ButtonId::OffsetPlus)] = placeFromRight(46.0f);
        buttonRects[static_cast<int>(ButtonId::OffsetMinus)] = placeFromRight(46.0f);
        right -= 4.0f;
        buttonRects[static_cast<int>(ButtonId::Next)] = placeFromRight(28.0f);
        buttonRects[static_cast<int>(ButtonId::PlayPause)] = placeFromRight(30.0f);
        buttonRects[static_cast<int>(ButtonId::Prev)] = placeFromRight(28.0f);
    }

    ButtonId HitTestButton(float dipX, float dipY) const {
        for (int i = 0; i < static_cast<int>(buttonRects.size()); ++i) {
            const auto& r = buttonRects[static_cast<std::size_t>(i)];
            if (dipX >= r.left && dipX <= r.right && dipY >= r.top && dipY <= r.bottom) {
                return static_cast<ButtonId>(i);
            }
        }
        return ButtonId::None;
    }

    void UpdatePosition() {
        if (!hwnd || ownerScreenRectPx.width <= 0.0f) {
            return;
        }
        const int wPx = std::max(1, static_cast<int>(std::lround(kPillWidthDip * dpiScale)));
        const int hPx = std::max(1, static_cast<int>(std::lround(kPillHeightDip * dpiScale)));
        const int gapPx = std::max(4, static_cast<int>(std::lround(8.0f * dpiScale)));

        int x = static_cast<int>(std::lround(ownerScreenRectPx.x + (ownerScreenRectPx.width - static_cast<float>(wPx)) * 0.5f));
        int y = static_cast<int>(std::lround(ownerScreenRectPx.y)) - hPx - gapPx;

        HMONITOR mon = MonitorFromWindow(ownerHwnd ? ownerHwnd : hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi)) {
            if (y < mi.rcWork.top + 4) {
                y = static_cast<int>(std::lround(ownerScreenRectPx.y + ownerScreenRectPx.height)) + gapPx;
            }
            x = std::clamp<int>(x, mi.rcWork.left + 4, std::max<int>(mi.rcWork.left + 4, mi.rcWork.right - wPx - 4));
            y = std::clamp<int>(y, mi.rcWork.top + 4, std::max<int>(mi.rcWork.top + 4, mi.rcWork.bottom - hPx - 4));
        }

        SetWindowPos(hwnd, HWND_TOPMOST, x, y, wPx, hPx, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    }

    void UpdateTargetVisibility() {
        const bool shouldShow = enabled && !clickThroughLocked && (mainHovered || pillHovered);
        targetOpacity = shouldShow ? 1.0f : 0.0f;
        if (shouldShow && hwnd && !IsWindowVisible(hwnd)) {
            UpdatePosition();
            ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        }
        if (hwnd) {
            SetTimer(hwnd, kFadeTimerId, kFadeTickMs, nullptr);
        }
    }

    void Render() {
        if (!d2dContext || !swapChain || !utilBrush) {
            return;
        }
        if (opacity <= 0.01f && targetOpacity <= 0.0f) {
            return;
        }

        ComputeButtonLayout();

        d2dContext->BeginDraw();
        d2dContext->Clear(D2D1::ColorF(0, 0, 0, 0));

        const D2D1_ROUNDED_RECT pill = D2D1::RoundedRect(
            D2D1::RectF(1.0f, 1.0f, kPillWidthDip - 1.0f, kPillHeightDip - 1.0f),
            12.0f, 12.0f);

        core::ColorRgba bg = darkMode
                                 ? core::ColorRgba{0.11f, 0.115f, 0.135f, 0.88f}
                                 : core::ColorRgba{0.96f, 0.96f, 0.98f, 0.92f};
        utilBrush->SetColor(ToD2D(bg, opacity));
        d2dContext->FillRoundedRectangle(pill, utilBrush.Get());

        utilBrush->SetColor(ToD2D(palette.cardBorder, opacity * 1.4f));
        d2dContext->DrawRoundedRectangle(pill, utilBrush.Get(), 1.0f);

        // Track title/artist label on left
        std::wstring trackText = L"No track playing";
        if (!track.title.empty() || !track.artist.empty()) {
            const std::wstring artistW = Utf8ToWide(track.artist);
            const std::wstring titleW = Utf8ToWide(track.title);
            trackText = artistW.empty() ? titleW : std::format(L"{} \u2022 {}", titleW, artistW);
        }
        const float textRight = buttonRects[static_cast<int>(ButtonId::Prev)].left - 8.0f;
        if (titleFormat && textRight > 14.0f) {
            utilBrush->SetColor(ToD2D(palette.textPrimary, opacity));
            d2dContext->DrawText(
                trackText.c_str(),
                static_cast<UINT32>(trackText.size()),
                titleFormat.Get(),
                D2D1::RectF(14.0f, 4.0f, textRight, kPillHeightDip - 4.0f),
                utilBrush.Get());
        }

        const auto drawBtnBg = [&](ButtonId id, bool accentHighlight = false) {
            const auto& r = buttonRects[static_cast<int>(id)];
            const bool isHover = (hoveredButton == id);
            const bool isPress = (pressedButton == id);
            if (isHover || isPress || accentHighlight) {
                core::ColorRgba fill = accentHighlight
                                           ? core::ColorRgba{palette.accent.r, palette.accent.g, palette.accent.b, isHover ? 0.28f : 0.18f}
                                           : core::ColorRgba{palette.textPrimary.r, palette.textPrimary.g, palette.textPrimary.b, isPress ? 0.16f : 0.10f};
                utilBrush->SetColor(ToD2D(fill, opacity));
                d2dContext->FillRoundedRectangle(D2D1::RoundedRect(r, 7.0f, 7.0f), utilBrush.Get());
            }
        };

        const auto drawGlyph = [&](ButtonId id, const wchar_t* glyph) {
            drawBtnBg(id);
            if (glyphFormat) {
                utilBrush->SetColor(ToD2D(palette.textPrimary, opacity));
                d2dContext->DrawText(glyph, 1, glyphFormat.Get(), buttonRects[static_cast<int>(id)], utilBrush.Get());
            }
        };

        drawGlyph(ButtonId::Prev, L"\uE892");
        drawGlyph(ButtonId::PlayPause, playbackStatus == core::PlaybackStatus::Playing ? L"\uE769" : L"\uE768");
        drawGlyph(ButtonId::Next, L"\uE893");

        const auto drawChip = [&](ButtonId id, const std::wstring& label, bool accentHighlight) {
            drawBtnBg(id, accentHighlight);
            if (chipFormat) {
                utilBrush->SetColor(ToD2D(accentHighlight ? palette.accent : palette.textSecondary, opacity));
                d2dContext->DrawText(
                    label.c_str(),
                    static_cast<UINT32>(label.size()),
                    chipFormat.Get(),
                    buttonRects[static_cast<int>(id)],
                    utilBrush.Get());
            }
        };

        if (isPlainEstimated) {
            drawChip(ButtonId::OffsetMinus, L"-0.1x", scrollSpeedMultiplier < 0.99f);
            drawChip(ButtonId::OffsetPlus, L"+0.1x", scrollSpeedMultiplier > 1.01f);
            drawChip(ButtonId::TapSync, L"Tap Sync", true);
        } else {
            drawChip(ButtonId::OffsetMinus, L"-100ms", offsetMs < 0);
            drawChip(ButtonId::OffsetPlus, L"+100ms", offsetMs > 0);
        }
        const std::wstring altLabel = alternateCount > 1
                                          ? std::format(L"Alt ({})", alternateCount)
                                          : L"Alt Lyrics";
        drawChip(ButtonId::AltLyrics, altLabel, alternateCount > 1);

        HRESULT hr = d2dContext->EndDraw();
        if (hr == D2DERR_RECREATE_TARGET) {
            CreateDeviceResources();
            return;
        }
        hr = swapChain->Present(1, 0);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
            CreateDeviceResources();
        }
    }

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_TIMER:
            if (wParam == kFadeTimerId) {
                const float diff = targetOpacity - opacity;
                if (std::abs(diff) <= 0.08f) {
                    opacity = targetOpacity;
                    KillTimer(hwnd, kFadeTimerId);
                    if (opacity <= 0.0f) {
                        ShowWindow(hwnd, SW_HIDE);
                        return 0;
                    }
                } else {
                    opacity += diff * 0.28f;
                }
                Render();
                return 0;
            }
            if (wParam == kLeaveGraceTimerId) {
                KillTimer(hwnd, kLeaveGraceTimerId);
                UpdateTargetVisibility();
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            if (!trackingMouseLeave) {
                TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&tme);
                trackingMouseLeave = true;
            }
            if (!pillHovered) {
                pillHovered = true;
                KillTimer(hwnd, kLeaveGraceTimerId);
                if (callbacks.onHoverStateChanged) {
                    callbacks.onHoverStateChanged(true);
                }
                UpdateTargetVisibility();
            }
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            const ButtonId hit = HitTestButton(dipX, dipY);
            if (hit != hoveredButton) {
                hoveredButton = hit;
                SetCursor(LoadCursorW(nullptr, hit != ButtonId::None ? IDC_HAND : IDC_ARROW));
                Render();
            }
            return 0;
        }

        case WM_MOUSELEAVE:
            trackingMouseLeave = false;
            pillHovered = false;
            hoveredButton = ButtonId::None;
            pressedButton = ButtonId::None;
            if (callbacks.onHoverStateChanged) {
                callbacks.onHoverStateChanged(false);
            }
            SetTimer(hwnd, kLeaveGraceTimerId, kLeaveGraceMs, nullptr);
            return 0;

        case WM_LBUTTONDOWN: {
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            pressedButton = HitTestButton(dipX, dipY);
            SetCapture(hwnd);
            Render();
            return 0;
        }

        case WM_LBUTTONUP: {
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            const ButtonId released = HitTestButton(dipX, dipY);
            const ButtonId clicked = (released == pressedButton) ? released : ButtonId::None;
            pressedButton = ButtonId::None;
            Render();

            switch (clicked) {
            case ButtonId::Prev:
                if (callbacks.onPrevious) callbacks.onPrevious();
                break;
            case ButtonId::PlayPause:
                if (callbacks.onPlayPause) callbacks.onPlayPause();
                break;
            case ButtonId::Next:
                if (callbacks.onNext) callbacks.onNext();
                break;
            case ButtonId::OffsetMinus:
                if (isPlainEstimated) {
                    if (callbacks.onAdjustScrollSpeed) callbacks.onAdjustScrollSpeed(-0.1f);
                } else if (callbacks.onAdjustOffset) {
                    callbacks.onAdjustOffset(-100);
                }
                break;
            case ButtonId::OffsetPlus:
                if (isPlainEstimated) {
                    if (callbacks.onAdjustScrollSpeed) callbacks.onAdjustScrollSpeed(0.1f);
                } else if (callbacks.onAdjustOffset) {
                    callbacks.onAdjustOffset(100);
                }
                break;
            case ButtonId::TapSync:
                if (isPlainEstimated && callbacks.onOpenTapToSync) {
                    callbacks.onOpenTapToSync();
                }
                break;
            case ButtonId::AltLyrics:
                if (callbacks.onCycleAltLyrics) callbacks.onCycleAltLyrics();
                break;
            default:
                break;
            }
            return 0;
        }

        case WM_DPICHANGED: {
            const UINT newDpi = HIWORD(wParam);
            dpiScale = static_cast<float>(newDpi) / 96.0f;
            if (swapChain) {
                const UINT pxW = std::max<UINT>(1, static_cast<UINT>(std::lround(kPillWidthDip * dpiScale)));
                const UINT pxH = std::max<UINT>(1, static_cast<UINT>(std::lround(kPillHeightDip * dpiScale)));
                d2dContext->SetTarget(nullptr);
                targetBitmap.Reset();
                swapChain->ResizeBuffers(0, pxW, pxH, DXGI_FORMAT_UNKNOWN, 0);
                CreateSwapChainBitmap();
            }
            UpdatePosition();
            Render();
            return 0;
        }

        case WM_DESTROY:
            KillTimer(hwnd, kFadeTimerId);
            KillTimer(hwnd, kLeaveGraceTimerId);
            ReleaseDeviceResources();
            hwnd = nullptr;
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
        Impl* self = nullptr;
        if (msg == WM_NCCREATE) {
            const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            self = static_cast<Impl*>(cs->lpCreateParams);
            self->hwnd = hwnd;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        } else {
            self = reinterpret_cast<Impl*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        }
        if (self != nullptr) {
            return self->HandleMessage(msg, wParam, lParam);
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
};

HoverOverlay::HoverOverlay()
    : impl_(std::make_unique<Impl>()) {}

HoverOverlay::~HoverOverlay() {
    Shutdown();
}

bool HoverOverlay::Initialize(core::NativeWindowHandle ownerHwnd, Callbacks callbacks) {
    impl_->ownerHwnd = reinterpret_cast<HWND>(ownerHwnd);
    impl_->callbacks = std::move(callbacks);
    impl_->RefreshPalette();
    if (!impl_->CreateDeviceIndependentResources()) {
        return false;
    }

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::WindowProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kHoverWindowClass;
    RegisterClassExW(&wc);

    const UINT dpi = impl_->ownerHwnd ? GetDpiForWindow(impl_->ownerHwnd) : GetDpiForSystem();
    impl_->dpiScale = static_cast<float>(dpi) / 96.0f;
    const int pxW = std::max(1, static_cast<int>(std::lround(kPillWidthDip * impl_->dpiScale)));
    const int pxH = std::max(1, static_cast<int>(std::lround(kPillHeightDip * impl_->dpiScale)));

    HWND hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST | WS_EX_NOACTIVATE,
        kHoverWindowClass,
        L"LyrxHoverBar",
        WS_POPUP,
        0, 0, pxW, pxH,
        impl_->ownerHwnd,
        nullptr,
        hInst,
        impl_.get());
    if (!hwnd) {
        core::Logger::LogHr(core::LogLevel::Error, "HoverOverlay", "CreateWindowExW", static_cast<std::int32_t>(GetLastError()));
        return false;
    }

    return impl_->CreateDeviceResources();
}

void HoverOverlay::Shutdown() {
    if (!impl_) {
        return;
    }
    if (impl_->hwnd) {
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
    impl_->ReleaseDeviceResources();
    impl_->titleFormat.Reset();
    impl_->chipFormat.Reset();
    impl_->glyphFormat.Reset();
    impl_->dwriteFactory.Reset();
    impl_->d2dFactory.Reset();
}

void HoverOverlay::SetEnabled(bool enabled) {
    impl_->enabled = enabled;
    if (!enabled) {
        impl_->mainHovered = false;
        impl_->pillHovered = false;
        impl_->opacity = 0.0f;
        impl_->targetOpacity = 0.0f;
        if (impl_->hwnd) {
            ShowWindow(impl_->hwnd, SW_HIDE);
        }
    } else {
        impl_->UpdateTargetVisibility();
    }
}

void HoverOverlay::SetClickThroughLocked(bool locked) {
    impl_->clickThroughLocked = locked;
    if (locked) {
        impl_->mainHovered = false;
        impl_->pillHovered = false;
        impl_->opacity = 0.0f;
        impl_->targetOpacity = 0.0f;
        if (impl_->hwnd) {
            ShowWindow(impl_->hwnd, SW_HIDE);
        }
    }
}

void HoverOverlay::SetMainWindowHovered(bool hovered) {
    impl_->mainHovered = hovered;
    if (hovered) {
        if (impl_->hwnd) {
            KillTimer(impl_->hwnd, kLeaveGraceTimerId);
        }
        impl_->UpdateTargetVisibility();
    } else if (impl_->hwnd) {
        SetTimer(impl_->hwnd, kLeaveGraceTimerId, kLeaveGraceMs, nullptr);
    }
}

void HoverOverlay::UpdateAnchorRect(const core::RectF& ownerScreenRectPx, float dpiScale) {
    impl_->ownerScreenRectPx = ownerScreenRectPx;
    if (dpiScale > 0.25f) {
        impl_->dpiScale = dpiScale;
    }
    impl_->UpdatePosition();
}

void HoverOverlay::SetTrackInfo(const core::MediaTrackInfo& track, core::PlaybackStatus status) {
    impl_->track = track;
    impl_->playbackStatus = status;
    impl_->Render();
}

void HoverOverlay::SetLyricsMeta(std::int32_t offsetMs,
                                 std::size_t alternateCount,
                                 bool isPlainEstimated,
                                 float scrollSpeedMultiplier) {
    impl_->offsetMs = offsetMs;
    impl_->alternateCount = alternateCount;
    impl_->isPlainEstimated = isPlainEstimated;
    impl_->scrollSpeedMultiplier = scrollSpeedMultiplier;
    impl_->Render();
}

void HoverOverlay::RefreshTheme() {
    impl_->RefreshPalette();
    impl_->Render();
}

bool HoverOverlay::IsHovered() const noexcept {
    return impl_->pillHovered;
}

core::NativeWindowHandle HoverOverlay::GetHwnd() const noexcept {
    return reinterpret_cast<core::NativeWindowHandle>(impl_->hwnd);
}

} // namespace lyrx::ui
