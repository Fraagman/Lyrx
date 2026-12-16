#include "ui/FlyoutMenu.hpp"

#include "config/BuiltinPresets.hpp"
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
#include <cmath>
#include <string>
#include <vector>

namespace lyrx::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr wchar_t kFlyoutClassName[] = L"LyrxFluentFlyoutWindow";
constexpr float kMenuWidthDip = 252.0f;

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

struct MenuRow {
    enum class Kind { SectionHeader, Divider, Action, Scene, Preset };
    Kind kind = Kind::Action;
    std::wstring label;
    std::wstring glyph;
    bool checked = false;
    std::string sceneId;
    core::PresetId presetId = core::PresetId::Ghost;
    int actionCode = 0; // 1=Align, 2=ClickThrough, 3=HoverBar, 4=Settings, 5=Exit
    D2D1_RECT_F rectDip{};
};

} // namespace

struct FlyoutMenu::Impl {
    HWND hwnd = nullptr;
    FlyoutMenuState state;
    FlyoutMenuCallbacks callbacks;
    std::vector<MenuRow> rows;
    int hoveredIndex = -1;
    float menuHeightDip = 320.0f;
    float dpiScale = 1.0f;
    FluentPalette palette;
    bool darkMode = true;
    bool acrylicApplied = false;

    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<IDWriteTextFormat> itemFormat;
    ComPtr<IDWriteTextFormat> headerFormat;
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
    ComPtr<ID2D1SolidColorBrush> brush;

    void BuildRows() {
        rows.clear();
        float y = 8.0f;

        auto addHeader = [&](std::wstring text) {
            MenuRow r;
            r.kind = MenuRow::Kind::SectionHeader;
            r.label = std::move(text);
            r.rectDip = D2D1::RectF(12.0f, y, kMenuWidthDip - 12.0f, y + 22.0f);
            y += 22.0f;
            rows.push_back(std::move(r));
        };

        auto addDivider = [&]() {
            MenuRow r;
            r.kind = MenuRow::Kind::Divider;
            r.rectDip = D2D1::RectF(10.0f, y + 4.0f, kMenuWidthDip - 10.0f, y + 5.0f);
            y += 9.0f;
            rows.push_back(std::move(r));
        };

        auto addItem = [&](MenuRow r) {
            r.rectDip = D2D1::RectF(6.0f, y, kMenuWidthDip - 6.0f, y + 30.0f);
            y += 30.0f;
            rows.push_back(std::move(r));
        };

        if (!state.scenes.empty()) {
            addHeader(L"Scenes");
            for (const auto& sc : state.scenes) {
                MenuRow r;
                r.kind = MenuRow::Kind::Scene;
                r.label = Utf8ToWide(sc.name);
                r.sceneId = sc.id;
                r.checked = (sc.id == state.activeSceneId);
                r.glyph = r.checked ? L"\uE73E" : L"\uE7F4";
                addItem(std::move(r));
            }
            addDivider();
        }

        addHeader(L"Presets");
        for (const auto& desc : config::BuiltinPresets::AllDescriptors()) {
            MenuRow r;
            r.kind = MenuRow::Kind::Preset;
            r.label = Utf8ToWide(desc.displayName);
            r.presetId = desc.id;
            r.checked = (desc.id == state.activePreset);
            r.glyph = r.checked ? L"\uE73E" : L"";
            addItem(std::move(r));
        }

        addDivider();

        {
            MenuRow r;
            r.kind = MenuRow::Kind::Action;
            r.label = L"Align to Surface (3D)";
            r.glyph = L"\uE809";
            r.checked = state.warpAlignActive;
            r.actionCode = 1;
            addItem(std::move(r));
        }
        {
            MenuRow r;
            r.kind = MenuRow::Kind::Action;
            r.label = L"Click-Through Lock";
            r.glyph = L"\uE72E";
            r.checked = state.clickThroughLocked;
            r.actionCode = 2;
            addItem(std::move(r));
        }
        {
            MenuRow r;
            r.kind = MenuRow::Kind::Action;
            r.label = L"Show Hover Bar";
            r.glyph = L"\uE8A9";
            r.checked = state.hoverBarEnabled;
            r.actionCode = 3;
            addItem(std::move(r));
        }
        if (state.plainLyricsActive) {
            MenuRow r;
            r.kind = MenuRow::Kind::Action;
            r.label = L"Tap-to-Sync Lyrics...";
            r.glyph = L"\uEC57";
            r.actionCode = 6;
            addItem(std::move(r));
        }

        addDivider();

        {
            MenuRow r;
            r.kind = MenuRow::Kind::Action;
            r.label = L"Settings...";
            r.glyph = L"\uE713";
            r.actionCode = 4;
            addItem(std::move(r));
        }
        {
            MenuRow r;
            r.kind = MenuRow::Kind::Action;
            r.label = L"Exit Lyrx";
            r.glyph = L"\uE7E8";
            r.actionCode = 5;
            addItem(std::move(r));
        }

        menuHeightDip = y + 8.0f;
    }

    bool EnsureFactories() {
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
        if (!itemFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_REGULAR,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                13.0f, L"", itemFormat.ReleaseAndGetAddressOf());
            if (itemFormat) {
                itemFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                itemFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            }
        }
        if (!headerFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI Variable", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                11.0f, L"", headerFormat.ReleaseAndGetAddressOf());
            if (headerFormat) {
                headerFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            }
        }
        if (!glyphFormat) {
            dwriteFactory->CreateTextFormat(
                L"Segoe Fluent Icons", nullptr, DWRITE_FONT_WEIGHT_REGULAR,
                DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                13.0f, L"", glyphFormat.ReleaseAndGetAddressOf());
            if (glyphFormat) {
                glyphFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                glyphFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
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

    bool CreateDeviceResources() {
        ReleaseDeviceResources();
        if (!hwnd || !EnsureFactories()) {
            return false;
        }
        const UINT pxW = std::max<UINT>(1, static_cast<UINT>(std::lround(kMenuWidthDip * dpiScale)));
        const UINT pxH = std::max<UINT>(1, static_cast<UINT>(std::lround(menuHeightDip * dpiScale)));

        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
            d3dDevice.ReleaseAndGetAddressOf(), nullptr, d3dContext.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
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
        d2dContext->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), brush.ReleaseAndGetAddressOf());
        return true;
    }

    void Render() {
        if (!d2dContext || !swapChain || !brush) {
            return;
        }

        d2dContext->BeginDraw();
        d2dContext->Clear(D2D1::ColorF(0, 0, 0, 0));

        const D2D1_ROUNDED_RECT bgRect = D2D1::RoundedRect(
            D2D1::RectF(1.0f, 1.0f, kMenuWidthDip - 1.0f, menuHeightDip - 1.0f),
            10.0f, 10.0f);

        const core::ColorRgba surfaceColor =
            darkMode
                ? core::ColorRgba{0.155f, 0.16f, 0.18f, acrylicApplied ? 0.72f : 0.94f}
                : core::ColorRgba{0.97f, 0.97f, 0.98f, acrylicApplied ? 0.76f : 0.96f};
        brush->SetColor(ToD2D(surfaceColor));
        d2dContext->FillRoundedRectangle(bgRect, brush.Get());

        brush->SetColor(ToD2D(palette.cardBorder, 1.5f));
        d2dContext->DrawRoundedRectangle(bgRect, brush.Get(), 1.0f);

        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            const auto& row = rows[static_cast<std::size_t>(i)];
            if (row.kind == MenuRow::Kind::Divider) {
                brush->SetColor(ToD2D(palette.cardBorder));
                d2dContext->DrawLine(
                    D2D1::Point2F(row.rectDip.left, row.rectDip.top),
                    D2D1::Point2F(row.rectDip.right, row.rectDip.top),
                    brush.Get(), 1.0f);
                continue;
            }
            if (row.kind == MenuRow::Kind::SectionHeader) {
                if (headerFormat) {
                    brush->SetColor(ToD2D(palette.textSecondary));
                    d2dContext->DrawText(
                        row.label.c_str(), static_cast<UINT32>(row.label.size()),
                        headerFormat.Get(), row.rectDip, brush.Get());
                }
                continue;
            }

            if (i == hoveredIndex) {
                brush->SetColor(ToD2D(palette.cardHoverBg));
                d2dContext->FillRoundedRectangle(
                    D2D1::RoundedRect(row.rectDip, 6.0f, 6.0f), brush.Get());
            }

            if (!row.glyph.empty() && glyphFormat) {
                const D2D1_RECT_F glyphRect = D2D1::RectF(
                    row.rectDip.left + 4.0f, row.rectDip.top,
                    row.rectDip.left + 30.0f, row.rectDip.bottom);
                brush->SetColor(ToD2D(row.checked ? palette.accent : palette.textSecondary));
                d2dContext->DrawText(
                    row.glyph.c_str(), static_cast<UINT32>(row.glyph.size()),
                    glyphFormat.Get(), glyphRect, brush.Get());
            }

            if (itemFormat) {
                const D2D1_RECT_F textRect = D2D1::RectF(
                    row.rectDip.left + 34.0f, row.rectDip.top,
                    row.rectDip.right - 10.0f, row.rectDip.bottom);
                brush->SetColor(ToD2D(row.checked ? palette.accent : palette.textPrimary));
                d2dContext->DrawText(
                    row.label.c_str(), static_cast<UINT32>(row.label.size()),
                    itemFormat.Get(), textRect, brush.Get());
            }
        }

        if (SUCCEEDED(d2dContext->EndDraw())) {
            swapChain->Present(1, 0);
        }
    }

    int HitTestRow(float dipX, float dipY) const {
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            const auto& row = rows[static_cast<std::size_t>(i)];
            if (row.kind == MenuRow::Kind::Divider || row.kind == MenuRow::Kind::SectionHeader) {
                continue;
            }
            if (dipX >= row.rectDip.left && dipX <= row.rectDip.right &&
                dipY >= row.rectDip.top && dipY <= row.rectDip.bottom) {
                return i;
            }
        }
        return -1;
    }

    void ActivateRow(int index) {
        if (index < 0 || index >= static_cast<int>(rows.size())) {
            return;
        }
        const MenuRow row = rows[static_cast<std::size_t>(index)];
        const FlyoutMenuCallbacks cbs = callbacks;

        if (hwnd) {
            DestroyWindow(hwnd);
            hwnd = nullptr;
        }

        if (row.kind == MenuRow::Kind::Scene && cbs.onSelectScene) {
            cbs.onSelectScene(row.sceneId);
        } else if (row.kind == MenuRow::Kind::Preset && cbs.onSelectPreset) {
            cbs.onSelectPreset(row.presetId);
        } else if (row.kind == MenuRow::Kind::Action) {
            switch (row.actionCode) {
            case 1: if (cbs.onToggleAlignSurface) cbs.onToggleAlignSurface(); break;
            case 2: if (cbs.onToggleClickThrough) cbs.onToggleClickThrough(); break;
            case 3: if (cbs.onToggleHoverBar) cbs.onToggleHoverBar(); break;
            case 4: if (cbs.onOpenSettings) cbs.onOpenSettings(); break;
            case 5: if (cbs.onExit) cbs.onExit(); break;
            case 6: if (cbs.onOpenTapToSync) cbs.onOpenTapToSync(); break;
            default: break;
            }
        }
    }

    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
        switch (msg) {
        case WM_ACTIVATE:
            if (LOWORD(wParam) == WA_INACTIVE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;

        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE) {
                DestroyWindow(hwnd);
                return 0;
            }
            break;

        case WM_MOUSEMOVE: {
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            const int hit = HitTestRow(dipX, dipY);
            if (hit != hoveredIndex) {
                hoveredIndex = hit;
                Render();
            }
            return 0;
        }

        case WM_LBUTTONUP: {
            const float dipX = static_cast<float>(static_cast<short>(LOWORD(lParam))) / dpiScale;
            const float dipY = static_cast<float>(static_cast<short>(HIWORD(lParam))) / dpiScale;
            const int hit = HitTestRow(dipX, dipY);
            if (hit >= 0) {
                ActivateRow(hit);
            } else {
                DestroyWindow(hwnd);
            }
            return 0;
        }

        case WM_DESTROY:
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

FlyoutMenu::FlyoutMenu()
    : impl_(std::make_unique<Impl>()) {}

FlyoutMenu::~FlyoutMenu() {
    Close();
}

void FlyoutMenu::ShowAt(
    core::NativeWindowHandle ownerHwnd,
    int screenX,
    int screenY,
    const FlyoutMenuState& state,
    FlyoutMenuCallbacks callbacks) {
    Close();

    impl_->state = state;
    impl_->callbacks = std::move(callbacks);
    impl_->hoveredIndex = -1;
    impl_->darkMode = FluentTheme::IsSystemDarkMode();
    impl_->palette = FluentTheme::BuildPalette(impl_->darkMode);
    impl_->BuildRows();

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = Impl::WindowProc;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kFlyoutClassName;
    RegisterClassExW(&wc);

    POINT pt{screenX, screenY};
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    HWND owner = reinterpret_cast<HWND>(ownerHwnd);
    const UINT dpi = owner ? GetDpiForWindow(owner) : GetDpiForSystem();
    impl_->dpiScale = static_cast<float>(dpi) / 96.0f;

    const int pxW = std::max(1, static_cast<int>(std::lround(kMenuWidthDip * impl_->dpiScale)));
    const int pxH = std::max(1, static_cast<int>(std::lround(impl_->menuHeightDip * impl_->dpiScale)));

    int x = screenX;
    int y = screenY;
    if (x + pxW > mi.rcWork.right - 4) {
        x = std::max<int>(mi.rcWork.left + 4, screenX - pxW);
    }
    if (y + pxH > mi.rcWork.bottom - 4) {
        y = std::max<int>(mi.rcWork.top + 4, screenY - pxH);
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
        kFlyoutClassName,
        L"LyrxFlyout",
        WS_POPUP,
        x, y, pxW, pxH,
        owner,
        nullptr,
        hInst,
        impl_.get());
    if (!hwnd) {
        return;
    }

    impl_->acrylicApplied = FluentTheme::ApplyWindowBackdrop(
        reinterpret_cast<core::NativeWindowHandle>(hwnd), impl_->darkMode, true);
    FluentTheme::ExtendFrameForTransparentSwapChain(reinterpret_cast<core::NativeWindowHandle>(hwnd));

    if (!impl_->CreateDeviceResources()) {
        DestroyWindow(hwnd);
        return;
    }

    ShowWindow(hwnd, SW_SHOW);
    SetForegroundWindow(hwnd);
    impl_->Render();
}

void FlyoutMenu::Close() {
    if (impl_ && impl_->hwnd) {
        DestroyWindow(impl_->hwnd);
        impl_->hwnd = nullptr;
    }
}

bool FlyoutMenu::IsOpen() const noexcept {
    return impl_ && impl_->hwnd != nullptr;
}

} // namespace lyrx::ui
