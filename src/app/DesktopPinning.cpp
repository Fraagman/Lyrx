#include "app/DesktopPinning.hpp"

#include <windows.h>

#include <cstring>

namespace lyrx::app {

namespace {

bool IsDesktopShellClassName(HWND hwnd) noexcept {
    if (!hwnd || !IsWindow(hwnd)) {
        return false;
    }
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, 64) <= 0) {
        return false;
    }
    return wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0;
}

BOOL CALLBACK EnumWorkerWProc(HWND hwnd, LPARAM lParam) {
    HWND shellView = FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr);
    if (shellView != nullptr) {
        *reinterpret_cast<HWND*>(lParam) = hwnd;
        return FALSE;
    }
    return TRUE;
}

HWND FindDesktopHostWindow() noexcept {
    // Windows 11 24H2 often hosts SHELLDLL_DefView directly under Progman;
    // Windows 10 and earlier Win11 builds may parent it under a WorkerW sibling.
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman && FindWindowExW(progman, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr) {
        return progman;
    }
    HWND workerHost = nullptr;
    EnumWindows(EnumWorkerWProc, reinterpret_cast<LPARAM>(&workerHost));
    if (workerHost != nullptr) {
        return workerHost;
    }
    return progman ? progman : GetShellWindow();
}

} // namespace

bool DesktopPinning::IsShowDesktopActive() noexcept {
    HWND fg = GetForegroundWindow();
    if (!fg) {
        return false;
    }
    if (IsDesktopShellClassName(fg)) {
        return true;
    }
    HWND desktopHost = FindDesktopHostWindow();
    if (desktopHost && fg == desktopHost) {
        return true;
    }
    HWND parent = GetParent(fg);
    return parent != nullptr && (parent == desktopHost || IsDesktopShellClassName(parent));
}

void DesktopPinning::ApplyZOrder(core::NativeWindowHandle handle, core::ZOrderMode mode) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }

    HWND insertAfter = HWND_NOTOPMOST;
    switch (mode) {
    case core::ZOrderMode::AlwaysOnTop:
        insertAfter = HWND_TOPMOST;
        break;
    case core::ZOrderMode::DesktopLayer:
        insertAfter = IsShowDesktopActive() ? HWND_TOP : HWND_BOTTOM;
        break;
    case core::ZOrderMode::Normal:
        insertAfter = HWND_NOTOPMOST;
        break;
    }

    SetWindowPos(hwnd, insertAfter, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void DesktopPinning::HandleWindowPosChanging(core::NativeWindowHandle, core::ZOrderMode mode, void* windowPosPtr) {
    if (mode != core::ZOrderMode::DesktopLayer || windowPosPtr == nullptr) {
        return;
    }
    auto* wp = static_cast<WINDOWPOS*>(windowPosPtr);
    if (!(wp->flags & SWP_NOZORDER)) {
        // When Show Desktop (Win+D) raises Progman/WorkerW, allow non-topmost HWND_TOP
        // so Lyrx stays above desktop icons; otherwise keep it pinned behind normal windows.
        wp->hwndInsertAfter = IsShowDesktopActive() ? HWND_TOP : HWND_BOTTOM;
    }
}

void DesktopPinning::EnsureDesktopLayerVisible(core::NativeWindowHandle handle, core::ZOrderMode mode) {
    if (mode != core::ZOrderMode::DesktopLayer) {
        return;
    }
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (!hwnd || !IsWindow(hwnd)) {
        return;
    }

    if (IsIconic(hwnd)) {
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
    }

    const bool showDesktop = IsShowDesktopActive();
    HWND desktopHost = FindDesktopHostWindow();

    if (showDesktop) {
        // Keep widget directly above the raised Progman / WorkerW desktop host during Win+D.
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }

    // Normal desktop state: keep below all normal application windows, but above desktopHost if possible.
    if (desktopHost && IsWindow(desktopHost)) {
        HWND aboveDesktop = GetWindow(desktopHost, GW_HWNDPREV);
        if (aboveDesktop != hwnd) {
            SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    } else {
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

} // namespace lyrx::app
