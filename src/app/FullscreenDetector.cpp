#include "app/FullscreenDetector.hpp"

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <cstring>

namespace lyrx::app {

namespace {

bool IsShellDesktopClass(HWND hwnd) {
    wchar_t cls[128]{};
    if (GetClassNameW(hwnd, cls, 128) <= 0) {
        return false;
    }
    return wcscmp(cls, L"Progman") == 0 ||
           wcscmp(cls, L"WorkerW") == 0 ||
           wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0;
}

} // namespace

bool FullscreenDetector::IsFullscreenAppActive(core::NativeWindowHandle ignoreHandle) {
    QUERY_USER_NOTIFICATION_STATE state{};
    if (SUCCEEDED(SHQueryUserNotificationState(&state))) {
        if (state == QUNS_BUSY ||
            state == QUNS_RUNNING_D3D_FULL_SCREEN ||
            state == QUNS_PRESENTATION_MODE) {
            return true;
        }
    }

    HWND fg = GetForegroundWindow();
    if (!fg || fg == reinterpret_cast<HWND>(ignoreHandle)) {
        return false;
    }
    if (!IsWindowVisible(fg) || IsIconic(fg) || IsShellDesktopClass(fg)) {
        return false;
    }

    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(fg, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0) {
        return false;
    }

    RECT fgRect{};
    if (!GetWindowRect(fg, &fgRect)) {
        return false;
    }

    HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return false;
    }

    const core::RectF fgBounds{
        static_cast<float>(fgRect.left),
        static_cast<float>(fgRect.top),
        static_cast<float>(fgRect.right - fgRect.left),
        static_cast<float>(fgRect.bottom - fgRect.top)
    };
    const core::RectF monBounds{
        static_cast<float>(mi.rcMonitor.left),
        static_cast<float>(mi.rcMonitor.top),
        static_cast<float>(mi.rcMonitor.right - mi.rcMonitor.left),
        static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top)
    };
    return IsRectCoveringMonitor(fgBounds, monBounds);
}

bool FullscreenDetector::IsRectCoveringMonitor(
    const core::RectF& windowRect,
    const core::RectF& monitorRect) noexcept {
    return windowRect.x <= monitorRect.x &&
           windowRect.y <= monitorRect.y &&
           (windowRect.x + windowRect.width) >= (monitorRect.x + monitorRect.width) &&
           (windowRect.y + windowRect.height) >= (monitorRect.y + monitorRect.height);
}

} // namespace lyrx::app
