#include "app/DesktopPinning.hpp"

#include <windows.h>

namespace lyrx::app {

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
        insertAfter = HWND_BOTTOM;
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
    // Keep desktop-pinned window behind normal app windows without hiding on Win+D.
    if (!(wp->flags & SWP_NOZORDER)) {
        wp->hwndInsertAfter = HWND_BOTTOM;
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
    SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

} // namespace lyrx::app
