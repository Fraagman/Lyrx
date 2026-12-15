#include "app/TrayIcon.hpp"

#include "ui/FluentTheme.hpp"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace lyrx::app {

namespace {

constexpr UINT kTrayIconId = 1;

// Renders a crisp 32x32 monochrome equalizer/lyrics waveform icon adapting to Light/Dark taskbar.
HICON CreateAdaptiveMonochromeIcon(bool lightTaskbar) {
    constexpr int kSize = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = kSize;
    bi.bV5Height = -kSize; // Top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HBITMAP colorBmp = CreateDIBSection(screenDc, reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screenDc);
    if (!colorBmp || !bits) {
        if (colorBmp) DeleteObject(colorBmp);
        return nullptr;
    }

    auto* pixels = static_cast<std::uint32_t*>(bits);
    std::memset(pixels, 0, kSize * kSize * sizeof(std::uint32_t));

    const std::uint8_t c = lightTaskbar ? 0x1A : 0xF5;
    auto blendPixel = [&](int x, int y, float alpha) {
        if (x < 0 || x >= kSize || y < 0 || y >= kSize) return;
        const std::uint8_t a = static_cast<std::uint8_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f);
        const std::uint8_t pr = static_cast<std::uint8_t>((c * a) / 255);
        pixels[y * kSize + x] = (static_cast<std::uint32_t>(a) << 24) |
                                (static_cast<std::uint32_t>(pr) << 16) |
                                (static_cast<std::uint32_t>(pr) << 8) |
                                static_cast<std::uint32_t>(pr);
    };

    // Rounded pill bars (4 lyric/equalizer bars)
    struct Bar { int x0, x1, y0, y1; };
    constexpr Bar kBars[] = {
        {4,  7,  11, 21},
        {10, 13, 6,  26},
        {16, 19, 9,  23},
        {22, 25, 13, 19}
    };
    for (const auto& b : kBars) {
        for (int y = b.y0; y <= b.y1; ++y) {
            for (int x = b.x0; x <= b.x1; ++x) {
                blendPixel(x, y, 1.0f);
            }
        }
    }

    HBITMAP maskBmp = CreateBitmap(kSize, kSize, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = maskBmp;
    ii.hbmColor = colorBmp;
    HICON icon = CreateIconIndirect(&ii);

    DeleteObject(maskBmp);
    DeleteObject(colorBmp);
    return icon;
}

} // namespace

struct TrayIcon::Impl {
    HWND ownerHwnd = nullptr;
    Callbacks callbacks;
    HICON hIcon = nullptr;
    bool added = false;
    bool lastLightTaskbar = false;
    UINT taskbarCreatedMsg = 0;
    std::wstring tooltip = L"Lyrx — Desktop Lyrics";

    void DestroyCurrentIcon() {
        if (hIcon) {
            DestroyIcon(hIcon);
            hIcon = nullptr;
        }
    }

    bool AddOrModify(DWORD message) {
        if (!ownerHwnd) {
            return false;
        }
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = ownerHwnd;
        nid.uID = kTrayIconId;
        nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
        nid.uCallbackMessage = kCallbackMessage;
        nid.hIcon = hIcon;
        wcsncpy_s(nid.szTip, tooltip.c_str(), _TRUNCATE);

        const BOOL ok = Shell_NotifyIconW(message, &nid);
        if (ok && message == NIM_ADD) {
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
            added = true;
        }
        return ok != FALSE;
    }
};

TrayIcon::TrayIcon()
    : impl_(std::make_unique<Impl>()) {}

TrayIcon::~TrayIcon() {
    Shutdown();
}

bool TrayIcon::Initialize(core::NativeWindowHandle ownerHandle, Callbacks callbacks) {
    impl_->ownerHwnd = reinterpret_cast<HWND>(ownerHandle);
    impl_->callbacks = std::move(callbacks);
    impl_->taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");

    impl_->lastLightTaskbar = ui::FluentTheme::IsSystemTaskbarLight();
    impl_->hIcon = CreateAdaptiveMonochromeIcon(impl_->lastLightTaskbar);
    return impl_->AddOrModify(NIM_ADD);
}

void TrayIcon::Shutdown() {
    if (!impl_) {
        return;
    }
    if (impl_->added && impl_->ownerHwnd) {
        NOTIFYICONDATAW nid{};
        nid.cbSize = sizeof(nid);
        nid.hWnd = impl_->ownerHwnd;
        nid.uID = kTrayIconId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
        impl_->added = false;
    }
    impl_->DestroyCurrentIcon();
    impl_->ownerHwnd = nullptr;
}

void TrayIcon::RefreshThemeIcon() {
    const bool lightTaskbar = ui::FluentTheme::IsSystemTaskbarLight();
    if (lightTaskbar == impl_->lastLightTaskbar && impl_->hIcon != nullptr) {
        return;
    }
    impl_->lastLightTaskbar = lightTaskbar;
    impl_->DestroyCurrentIcon();
    impl_->hIcon = CreateAdaptiveMonochromeIcon(lightTaskbar);
    if (impl_->added) {
        impl_->AddOrModify(NIM_MODIFY);
    }
}

void TrayIcon::RecreateOnTaskbarRestart() {
    impl_->added = false;
    impl_->AddOrModify(NIM_ADD);
}

void TrayIcon::UpdateTooltip(const std::wstring& tip) {
    impl_->tooltip = tip;
    if (impl_->added) {
        impl_->AddOrModify(NIM_MODIFY);
    }
}

bool TrayIcon::HandleMessage(std::uint32_t msg, std::uintptr_t, std::intptr_t lParam) {
    if (impl_->taskbarCreatedMsg != 0 && msg == impl_->taskbarCreatedMsg) {
        RecreateOnTaskbarRestart();
        return true;
    }
    if (msg != kCallbackMessage) {
        return false;
    }

    const UINT event = LOWORD(static_cast<DWORD_PTR>(lParam));
    if (event == WM_RBUTTONUP || event == WM_CONTEXTMENU || event == WM_LBUTTONUP || event == NIN_SELECT) {
        POINT pt{};
        GetCursorPos(&pt);
        if (impl_->callbacks.onOpenFlyout) {
            impl_->callbacks.onOpenFlyout(pt.x, pt.y);
        }
        return true;
    }
    if (event == WM_LBUTTONDBLCLK) {
        if (impl_->callbacks.onOpenSettings) {
            impl_->callbacks.onOpenSettings();
        }
        return true;
    }
    return true;
}

std::uint32_t TrayIcon::GetTaskbarCreatedMessageId() const noexcept {
    return impl_->taskbarCreatedMsg;
}

} // namespace lyrx::app
