#include "ui/TapToSyncHud.hpp"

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
#include <vector>

namespace lyrx::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kTapHudClassName[] = L"LyrxTapToSyncHudWindow";
constexpr UINT_PTR kClockTimerId = 201;
constexpr UINT kClockTickMs = 33;
constexpr float kHudWidthDip = 480.0f;
constexpr float kHudHeightDip = 228.0f;

enum class HudButton : int {
    None = -1,
    Stamp = 0,
    Undo = 1,
    Save = 2,
    Cancel = 3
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

std::wstring FormatTimestamp(std::int64_t ms) {
    const std::int64_t clamped = std::max<std::int64_t>(0, ms);
    const std::int64_t minutes = clamped / 60000;
    const std::int64_t seconds = (clamped % 60000) / 1000;
    const std::int64_t centis = (clamped % 1000) / 10;
    return std::format(L"{:02d}:{:02d}.{:02d}", minutes, seconds, centis);
}

} // namespace

struct TapToSyncHud::Impl {
    HWND ownerHwnd = nullptr;
    HWND hwnd = nullptr;
    Callbacks callbacks;

    core::MediaTrackInfo track;
    std::int64_t docDurationMs = 0;
    std::vector<core::LyricLine> lines;
    std::size_t currentIndex = 0;
    bool open = false;

    float dpiScale = 1.0f;
    FluentPalette palette;
    bool darkMode = true;

    HudButton hoveredButton = HudButton::None;
    HudButton pressedButton = HudButton::None;
    std::array<D2D1_RECT_F, 4> buttonRects{};

    bool dragging = false;
    POINT dragStartScreen{};
    POINT windowStartScreen{};

    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<IDWriteTextFormat> headerFormat;
    ComPtr<IDWriteTextFormat> clockFormat;
    ComPtr<IDWriteTextFormat> activeLineFormat;
    ComPtr<IDWriteTextFormat> nextLineFormat;
    ComPtr<IDWriteTextFormat> buttonFormat;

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
    ComPtr<ID2D1SolidColorBrush> brush;

    void RefreshPalette() {
        darkMode = FluentTheme::IsSystemDarkMode();
        palette = FluentTheme::BuildPalette(darkMode);
    }

    bool EnsureIndependentResources() {
        if (!d2dFactory && FAILED(D2D1CreateFactory(
                               D2D1_FACTORY_TYPE_SINGLE_THREADED,
                               __uuidof(ID2D1Factory1),
                               nullptr,
                               reinterpret_cast<void**>(d2dFactory.ReleaseAndGetAddressOf())))) {
            return false;
        }
        if (!dwriteFactory && FAILED(DWriteCreateFactory(
                                  DWRITE_FACTORY_TYPE_SHARED,
                                  __uuidof(IDWriteFactory),
                                  reinterpret_cast<IUnknown**>(dwriteFactory.ReleaseAndGetAddressOf())))) {
            return false;
        }
        if (!headerFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                12.5f, L"", headerFormat.ReleaseAndGetAddressOf());
            if (headerFormat) {
                headerFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                headerFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                headerFormat->SetTrimming(&trimming, nullptr);
            }
        }
        if (!clockFormat) {
            dwriteFactory->CreateTextFormat(
                L"Consolas", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                13.5f, L"", clockFormat.ReleaseAndGetAddressOf());
            if (clockFormat) {
                clockFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
                clockFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }
        if (!activeLineFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                19.0f, L"", activeLineFormat.ReleaseAndGetAddressOf());
            if (activeLineFormat) {
                activeLineFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                activeLineFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                activeLineFormat->SetTrimming(&trimming, nullptr);
            }
        }
        if (!nextLineFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_REGULAR,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                13.0f, L"", nextLineFormat.ReleaseAndGetAddressOf());
            if (nextLineFormat) {
                nextLineFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                nextLineFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                DWRITE_TRIMMING trimming{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                nextLineFormat->SetTrimming(&trimming, nullptr);
            }
        }
        if (!buttonFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                12.0f, L"", buttonFormat.ReleaseAndGetAddressOf());
            if (buttonFormat) {
                buttonFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                buttonFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }
        return true;
    }

    void ReleaseDeviceResources() {
        if (d2dContext) {
            d2dContext->SetTarget(nullptr);
        }
        brush.Reset();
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
        if (FAILED(d2dContext->CreateBitmapFromDxgiSurface(
                surface.Get(), &props, targetBitmap.ReleaseAndGetAddressOf()))) {
            return false;
        }
        d2dContext->SetTarget(targetBitmap.Get());
        d2dContext->SetDpi(dpi, dpi);
        return true;
    }

    bool CreateDeviceResources() {
        ReleaseDeviceResources();
        if (!hwnd || !EnsureIndependentResources()) {
            return false;
        }
        const UINT pxW = std::max<UINT>(1, static_cast<UINT>(std::lround(kHudWidthDip * dpiScale)));
        const UINT pxH = std::max<UINT>(1, static_cast<UINT>(std::lround(kHudHeightDip * dpiScale)));

        const D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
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
        if (FAILED(hr) || FAILED(d3dDevice.As(&dxgiDevice))) {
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
        d2dContext->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), brush.ReleaseAndGetAddressOf());
        return true;
    }

    void ComputeButtonLayout() {
        const float y1 = kHudHeightDip - 16.0f;
        const float y0 = y1 - 34.0f;
        buttonRects[static_cast<int>(HudButton::Stamp)] = D2D1::RectF(18.0f, y0, 152.0f, y1);
        buttonRects[static_cast<int>(HudButton::Undo)] = D2D1::RectF(162.0f, y0, 268.0f, y1);
        buttonRects[static_cast<int>(HudButton::Save)] = D2D1::RectF(278.0f, y0, 380.0f, y1);
        buttonRects[static_cast<int>(HudButton::Cancel)] = D2D1::RectF(390.0f, y0, kHudWidthDip - 18.0f, y1);
    }

    HudButton HitTest(float dipX, float dipY) const {
        for (int i = 0; i < static_cast<int>(buttonRects.size()); ++i) {
            const auto& r = buttonRects[static_cast<std::size_t>(i)];
            if (dipX >= r.left && dipX <= r.right && dipY >= r.top && dipY <= r.bottom) {
                return static_cast<HudButton>(i);
            }
        }
        return HudButton::None;
    }

    void StampCurrentLine() {
        if (currentIndex >= lines.size()) {
            return;
        }
        std::int64_t ts = callbacks.getCurrentTimestampMs
                              ? callbacks.getCurrentTimestampMs()
                              : 0;
        ts = std::max<std::int64_t>(0, ts);
        if (currentIndex > 0) {
            const std::int64_t prevStart = lines[currentIndex - 1].startMs;
            ts = std::max<std::int64_t>(ts, prevStart + 100);
            lines[currentIndex - 1].endMs = ts;
        }
        lines[currentIndex].startMs = ts;
        lines[currentIndex].endMs = std::max<std::int64_t>(ts + 4000, docDurationMs);
        ++currentIndex;
        Render();
    }

    void UndoLastStamp() {
        if (currentIndex == 0) {
            return;
        }
        --currentIndex;
        lines[currentIndex].startMs = 0;
        lines[currentIndex].endMs = 0;
        if (currentIndex > 0) {
            lines[currentIndex - 1].endMs =
                std::max<std::int64_t>(lines[currentIndex - 1].startMs + 4000, docDurationMs);
        }
        Render();
    }

    void SaveAndClose() {
        if (currentIndex == 0) {
            return;
        }
        std::vector<core::LyricLine> out;
        out.reserve(currentIndex);
        for (std::size_t i = 0; i < currentIndex; ++i) {
            core::LyricLine line = lines[i];
            if (i + 1 < currentIndex) {
                line.endMs = std::max<std::int64_t>(line.startMs + 100, lines[i + 1].startMs);
            } else {
                line.endMs = std::max<std::int64_t>(line.startMs + 4000, docDurationMs);
            }
            out.push_back(std::move(line));
        }
        auto onSave = callbacks.onSave;
        CloseWindow();
        if (onSave) {
            onSave(std::move(out));
        }
    }

    void CancelAndClose() {
        auto onClose = callbacks.onClose;
        CloseWindow();
        if (onClose) {
            onClose();
        }
    }

    void CloseWindow() {
        open = false;
        if (hwnd) {
            KillTimer(hwnd, kClockTimerId);
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }
        ReleaseDeviceResources();
    }

    void Render() {
        if (!open || !d2dContext || !swapChain || !brush) {
            return;
        }
        ComputeButtonLayout();

        d2dContext->BeginDraw();
        d2dContext->Clear(D2D1::ColorF(0, 0, 0, 0));

        const D2D1_ROUNDED_RECT bgRect = D2D1::RoundedRect(
            D2D1::RectF(1.0f, 1.0f, kHudWidthDip - 1.0f, kHudHeightDip - 1.0f),
            14.0f, 14.0f);
        const core::ColorRgba surface = darkMode
                                            ? core::ColorRgba{0.11f, 0.115f, 0.138f, 0.94f}
                                            : core::ColorRgba{0.97f, 0.97f, 0.99f, 0.96f};
        brush->SetColor(ToD2D(surface));
        d2dContext->FillRoundedRectangle(bgRect, brush.Get());
        brush->SetColor(ToD2D(palette.cardBorder, 1.6f));
        d2dContext->DrawRoundedRectangle(bgRect, brush.Get(), 1.0f);

        const std::wstring trackTitle = Utf8ToWide(
            track.artist.empty() ? track.title : (track.title + " - " + track.artist));
        const std::wstring header = std::format(
            L"Tap-to-Sync  ({}/{})  \u2022  {}",
            currentIndex,
            lines.size(),
            trackTitle.empty() ? L"Plain Lyrics" : trackTitle);
        if (headerFormat) {
            brush->SetColor(ToD2D(palette.textSecondary));
            d2dContext->DrawText(
                header.c_str(), static_cast<UINT32>(header.size()),
                headerFormat.Get(), D2D1::RectF(18.0f, 12.0f, kHudWidthDip - 108.0f, 36.0f),
                brush.Get());
        }

        const std::int64_t nowMs = callbacks.getCurrentTimestampMs
                                       ? callbacks.getCurrentTimestampMs()
                                       : 0;
        const std::wstring clockText = FormatTimestamp(nowMs);
        if (clockFormat) {
            brush->SetColor(ToD2D(palette.accent));
            d2dContext->DrawText(
                clockText.c_str(), static_cast<UINT32>(clockText.size()),
                clockFormat.Get(), D2D1::RectF(kHudWidthDip - 110.0f, 12.0f, kHudWidthDip - 18.0f, 36.0f),
                brush.Get());
        }

        // Progress bar
        const float barLeft = 18.0f;
        const float barRight = kHudWidthDip - 18.0f;
        const float ratio = lines.empty()
                                ? 0.0f
                                : std::clamp(static_cast<float>(currentIndex) / static_cast<float>(lines.size()), 0.0f, 1.0f);
        brush->SetColor(ToD2D(palette.cardBorder));
        d2dContext->FillRoundedRectangle(
            D2D1::RoundedRect(D2D1::RectF(barLeft, 41.0f, barRight, 45.0f), 2.0f, 2.0f),
            brush.Get());
        if (ratio > 0.0f) {
            brush->SetColor(ToD2D(palette.accent));
            d2dContext->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(barLeft, 41.0f, barLeft + (barRight - barLeft) * ratio, 45.0f),
                    2.0f, 2.0f),
                brush.Get());
        }

        // Active line card
        const D2D1_ROUNDED_RECT stageRect = D2D1::RoundedRect(
            D2D1::RectF(18.0f, 54.0f, kHudWidthDip - 18.0f, 162.0f), 10.0f, 10.0f);
        brush->SetColor(ToD2D(palette.cardBg));
        d2dContext->FillRoundedRectangle(stageRect, brush.Get());

        const std::wstring currentLineW = (currentIndex < lines.size())
                                              ? Utf8ToWide(lines[currentIndex].text)
                                              : L"All lines stamped! Click Save .lrc to apply.";
        if (activeLineFormat) {
            brush->SetColor(ToD2D(currentIndex < lines.size() ? palette.textPrimary : palette.accent));
            d2dContext->DrawText(
                currentLineW.c_str(), static_cast<UINT32>(currentLineW.size()),
                activeLineFormat.Get(), D2D1::RectF(28.0f, 58.0f, kHudWidthDip - 28.0f, 124.0f),
                brush.Get());
        }

        const std::wstring nextLineW = (currentIndex + 1 < lines.size())
                                           ? (L"Next: " + Utf8ToWide(lines[currentIndex + 1].text))
                                           : (currentIndex < lines.size() ? L"Last line" : L"Press Backspace to adjust the final line.");
        if (nextLineFormat) {
            brush->SetColor(ToD2D(palette.textSecondary));
            d2dContext->DrawText(
                nextLineW.c_str(), static_cast<UINT32>(nextLineW.size()),
                nextLineFormat.Get(), D2D1::RectF(28.0f, 126.0f, kHudWidthDip - 28.0f, 156.0f),
                brush.Get());
        }

        const auto drawBtn = [&](HudButton id, const std::wstring& label, bool primary, bool enabled) {
            const auto& r = buttonRects[static_cast<int>(id)];
            const bool hovered = enabled && (hoveredButton == id);
            const bool pressed = enabled && (pressedButton == id);
            core::ColorRgba bg = primary
                                     ? palette.accent
                                     : core::ColorRgba{palette.textPrimary.r, palette.textPrimary.g, palette.textPrimary.b, 0.11f};
            if (primary) {
                bg.a = !enabled ? 0.30f : (pressed ? 0.78f : (hovered ? 0.96f : 0.88f));
            } else {
                bg.a = !enabled ? 0.04f : (pressed ? 0.22f : (hovered ? 0.17f : 0.10f));
            }
            brush->SetColor(ToD2D(bg));
            d2dContext->FillRoundedRectangle(D2D1::RoundedRect(r, 8.0f, 8.0f), brush.Get());

            if (buttonFormat) {
                core::ColorRgba fg = primary ? core::ColorRgba{1.0f, 1.0f, 1.0f, 1.0f} : palette.textPrimary;
                if (!enabled) {
                    fg.a *= 0.40f;
                }
                brush->SetColor(ToD2D(fg));
                d2dContext->DrawText(
                    label.c_str(), static_cast<UINT32>(label.size()),
                    buttonFormat.Get(), r, brush.Get());
            }
        };

        drawBtn(HudButton::Stamp, L"Space: Stamp", true, currentIndex < lines.size());
        drawBtn(HudButton::Undo, L"Undo (Bksp)", false, currentIndex > 0);
        drawBtn(HudButton::Save, L"Save .lrc", currentIndex >= lines.size() && !lines.empty(), currentIndex > 0);
        drawBtn(HudButton::Cancel, L"Cancel", false, true);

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
            if (wParam == kClockTimerId) {
                Render();
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (wParam == VK_SPACE) {
                StampCurrentLine();
                return 0;
            }
            if (wParam == VK_BACK) {
                UndoLastStamp();
                return 0;
            }
            if (wParam == VK_RETURN && currentIndex > 0) {
                SaveAndClose();
                return 0;
            }
            if (wParam == VK_ESCAPE) {
                CancelAndClose();
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            if (dragging) {
                POINT pt{};
                GetCursorPos(&pt);
                SetWindowPos(
                    hwnd, nullptr,
                    windowStartScreen.x + (pt.x - dragStartScreen.x),
                    windowStartScreen.y + (pt.y - dragStartScreen.y),
                    0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            const HudButton hit = HitTest(dipX, dipY);
            if (hit != hoveredButton) {
                hoveredButton = hit;
                SetCursor(LoadCursorW(nullptr, hit != HudButton::None ? IDC_HAND : IDC_ARROW));
                Render();
            }
            return 0;
        }

        case WM_LBUTTONDOWN: {
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            pressedButton = HitTest(dipX, dipY);
            if (pressedButton == HudButton::None) {
                dragging = true;
                GetCursorPos(&dragStartScreen);
                RECT wr{};
                GetWindowRect(hwnd, &wr);
                windowStartScreen = {wr.left, wr.top};
            }
            SetCapture(hwnd);
            Render();
            return 0;
        }

        case WM_LBUTTONUP: {
            if (GetCapture() == hwnd) {
                ReleaseCapture();
            }
            if (dragging) {
                dragging = false;
                return 0;
            }
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            const HudButton released = HitTest(dipX, dipY);
            const HudButton clicked = (released == pressedButton) ? released : HudButton::None;
            pressedButton = HudButton::None;
            Render();

            switch (clicked) {
            case HudButton::Stamp:
                StampCurrentLine();
                break;
            case HudButton::Undo:
                UndoLastStamp();
                break;
            case HudButton::Save:
                SaveAndClose();
                break;
            case HudButton::Cancel:
                CancelAndClose();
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
                const UINT pxW = std::max<UINT>(1, static_cast<UINT>(std::lround(kHudWidthDip * dpiScale)));
                const UINT pxH = std::max<UINT>(1, static_cast<UINT>(std::lround(kHudHeightDip * dpiScale)));
                d2dContext->SetTarget(nullptr);
                targetBitmap.Reset();
                swapChain->ResizeBuffers(0, pxW, pxH, DXGI_FORMAT_UNKNOWN, 0);
                CreateSwapChainBitmap();
            }
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested) {
                SetWindowPos(
                    hwnd, nullptr,
                    suggested->left, suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            Render();
            return 0;
        }

        case WM_DESTROY:
            open = false;
            KillTimer(hwnd, kClockTimerId);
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

TapToSyncHud::TapToSyncHud()
    : impl_(std::make_unique<Impl>()) {}

TapToSyncHud::~TapToSyncHud() {
    Close();
}

void TapToSyncHud::Open(core::NativeWindowHandle ownerHwnd,
                        const core::MediaTrackInfo& track,
                        const core::LyricsDocument& plainDoc,
                        const core::RectF& anchorScreenRectPx,
                        Callbacks callbacks) {
    Close();

    impl_->ownerHwnd = reinterpret_cast<HWND>(ownerHwnd);
    impl_->track = track;
    impl_->docDurationMs = std::max<std::int64_t>(plainDoc.durationMs, track.durationMs);
    impl_->callbacks = std::move(callbacks);
    impl_->lines.clear();
    impl_->currentIndex = 0;

    for (const auto& line : plainDoc.lines) {
        if (!line.text.empty()) {
            core::LyricLine copy = line;
            copy.startMs = 0;
            copy.endMs = 0;
            copy.words.clear();
            impl_->lines.push_back(std::move(copy));
        }
    }
    if (impl_->lines.empty()) {
        return;
    }

    impl_->RefreshPalette();
    if (!impl_->EnsureIndependentResources()) {
        return;
    }

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::WindowProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kTapHudClassName;
    RegisterClassExW(&wc);

    const UINT dpi = impl_->ownerHwnd ? GetDpiForWindow(impl_->ownerHwnd) : GetDpiForSystem();
    impl_->dpiScale = static_cast<float>(dpi) / 96.0f;
    const int pxW = std::max(1, static_cast<int>(std::lround(kHudWidthDip * impl_->dpiScale)));
    const int pxH = std::max(1, static_cast<int>(std::lround(kHudHeightDip * impl_->dpiScale)));

    int x = static_cast<int>(std::lround(
        anchorScreenRectPx.x + (anchorScreenRectPx.width - static_cast<float>(pxW)) * 0.5f));
    int y = static_cast<int>(std::lround(anchorScreenRectPx.y + anchorScreenRectPx.height)) + 12;

    HMONITOR mon = impl_->ownerHwnd
                       ? MonitorFromWindow(impl_->ownerHwnd, MONITOR_DEFAULTTONEAREST)
                       : MonitorFromPoint(POINT{x, y}, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        if (y + pxH > mi.rcWork.bottom - 8) {
            y = static_cast<int>(std::lround(anchorScreenRectPx.y)) - pxH - 12;
        }
        x = std::clamp<int>(x, mi.rcWork.left + 8, std::max<int>(mi.rcWork.left + 8, mi.rcWork.right - pxW - 8));
        y = std::clamp<int>(y, mi.rcWork.top + 8, std::max<int>(mi.rcWork.top + 8, mi.rcWork.bottom - pxH - 8));
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kTapHudClassName,
        L"Lyrx Tap-to-Sync",
        WS_POPUP,
        x, y, pxW, pxH,
        impl_->ownerHwnd,
        nullptr,
        hInst,
        impl_.get());
    if (!hwnd) {
        core::Logger::LogHr(
            core::LogLevel::Error,
            "TapToSyncHud",
            "CreateWindowExW",
            static_cast<std::int32_t>(GetLastError()));
        return;
    }

    if (!impl_->CreateDeviceResources()) {
        DestroyWindow(hwnd);
        impl_->hwnd = nullptr;
        return;
    }

    impl_->open = true;
    SetTimer(hwnd, kClockTimerId, kClockTickMs, nullptr);
    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    impl_->Render();
}

void TapToSyncHud::Close() {
    if (impl_) {
        impl_->CloseWindow();
    }
}

void TapToSyncHud::Tick() {
    if (impl_ && impl_->open) {
        impl_->Render();
    }
}

void TapToSyncHud::RefreshTheme() {
    if (impl_ && impl_->open) {
        impl_->RefreshPalette();
        impl_->Render();
    }
}

bool TapToSyncHud::IsOpen() const noexcept {
    return impl_ && impl_->open;
}

} // namespace lyrx::ui
