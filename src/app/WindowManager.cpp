#include "app/WindowManager.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <format>

namespace lyrx::app {

namespace {

std::string WideToUtf8(const wchar_t* wide) {
    if (!wide || wide[0] == L'\0') {
        return {};
    }
    const int len = static_cast<int>(wcslen(wide));
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, len, nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, len, out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace

std::string WindowManager::BuildMonitorResolutionKey(core::NativeWindowHandle handle) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    HMONITOR mon = hwnd ? MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
                        : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return "PRIMARY";
    }

    const int w = mi.rcMonitor.right - mi.rcMonitor.left;
    const int h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    std::string dev = WideToUtf8(mi.szDevice);
    std::replace(dev.begin(), dev.end(), '\\', '_');
    std::replace(dev.begin(), dev.end(), '.', '_');
    return std::format("{}_{}x{}", dev, w, h);
}

core::RectF WindowManager::GetWindowBounds(core::NativeWindowHandle handle) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    RECT rc{};
    if (!hwnd || !GetWindowRect(hwnd, &rc)) {
        return {};
    }
    return {
        static_cast<float>(rc.left),
        static_cast<float>(rc.top),
        static_cast<float>(rc.right - rc.left),
        static_cast<float>(rc.bottom - rc.top)
    };
}

core::RectF WindowManager::ClampBoundsToWorkArea(const core::RectF& desired, const core::RectF& workArea) {
    const float minW = 100.0f;
    const float minH = 48.0f;
    const float maxW = std::max(minW, workArea.width);
    const float maxH = std::max(minH, workArea.height);
    const float w = std::clamp(desired.width, minW, maxW);
    const float h = std::clamp(desired.height, minH, maxH);
    const float maxX = std::max(workArea.x, workArea.x + workArea.width - w);
    const float maxY = std::max(workArea.y, workArea.y + workArea.height - h);
    const float x = std::clamp(desired.x, workArea.x, maxX);
    const float y = std::clamp(desired.y, workArea.y, maxY);
    return {x, y, w, h};
}

void WindowManager::ApplyBoundsSafe(core::NativeWindowHandle handle, const core::RectF& bounds) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (!hwnd || bounds.width < 100.0f || bounds.height < 48.0f) {
        return;
    }

    RECT desired{
        static_cast<LONG>(std::lround(bounds.x)),
        static_cast<LONG>(std::lround(bounds.y)),
        static_cast<LONG>(std::lround(bounds.x + bounds.width)),
        static_cast<LONG>(std::lround(bounds.y + bounds.height))
    };

    HMONITOR mon = MonitorFromRect(&desired, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);

    const core::RectF workArea{
        static_cast<float>(mi.rcWork.left),
        static_cast<float>(mi.rcWork.top),
        static_cast<float>(mi.rcWork.right - mi.rcWork.left),
        static_cast<float>(mi.rcWork.bottom - mi.rcWork.top)
    };
    const core::RectF clamped = ClampBoundsToWorkArea(bounds, workArea);

    SetWindowPos(
        hwnd,
        nullptr,
        static_cast<int>(std::lround(clamped.x)),
        static_cast<int>(std::lround(clamped.y)),
        static_cast<int>(std::lround(clamped.width)),
        static_cast<int>(std::lround(clamped.height)),
        SWP_NOZORDER | SWP_NOACTIVATE);
}

void WindowManager::EnsureOnScreen(core::NativeWindowHandle handle) {
    ApplyBoundsSafe(handle, GetWindowBounds(handle));
}

void WindowManager::ApplyMagneticSnap(core::NativeWindowHandle handle, void* rectPtr, int snapThresholdPx) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (!hwnd || !rectPtr) {
        return;
    }

    RECT* rc = static_cast<RECT*>(rectPtr);
    HMONITOR mon = MonitorFromRect(rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }

    const int w = rc->right - rc->left;
    const int h = rc->bottom - rc->top;
    const RECT& work = mi.rcWork;

    // Horizontal edge + center snap
    const int workCenterX = (work.left + work.right) / 2;
    const int rectCenterX = (rc->left + rc->right) / 2;
    if (std::abs(rc->left - work.left) <= snapThresholdPx) {
        rc->left = work.left;
        rc->right = work.left + w;
    } else if (std::abs(rc->right - work.right) <= snapThresholdPx) {
        rc->right = work.right;
        rc->left = work.right - w;
    } else if (std::abs(rectCenterX - workCenterX) <= snapThresholdPx) {
        rc->left = workCenterX - w / 2;
        rc->right = rc->left + w;
    }

    // Vertical edge + center snap
    const int workCenterY = (work.top + work.bottom) / 2;
    const int rectCenterY = (rc->top + rc->bottom) / 2;
    if (std::abs(rc->top - work.top) <= snapThresholdPx) {
        rc->top = work.top;
        rc->bottom = work.top + h;
    } else if (std::abs(rc->bottom - work.bottom) <= snapThresholdPx) {
        rc->bottom = work.bottom;
        rc->top = work.bottom - h;
    } else if (std::abs(rectCenterY - workCenterY) <= snapThresholdPx) {
        rc->top = workCenterY - h / 2;
        rc->bottom = rc->top + h;
    }
}

void WindowManager::SetClickThroughLocked(core::NativeWindowHandle handle, bool locked) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (!hwnd) {
        return;
    }
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (locked) {
        exStyle |= WS_EX_TRANSPARENT;
    } else {
        exStyle &= ~WS_EX_TRANSPARENT;
    }
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exStyle);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

} // namespace lyrx::app
