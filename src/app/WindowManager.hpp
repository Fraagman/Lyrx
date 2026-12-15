#pragma once

#include "core/Types.hpp"

#include <string>

namespace lyrx::app {

class WindowManager {
public:
    static std::string BuildMonitorResolutionKey(core::NativeWindowHandle hwnd);
    static core::RectF GetWindowBounds(core::NativeWindowHandle hwnd);
    static void ApplyBoundsSafe(core::NativeWindowHandle hwnd, const core::RectF& bounds);
    [[nodiscard]] static core::RectF ClampBoundsToWorkArea(
        const core::RectF& desired,
        const core::RectF& workArea);
    static void EnsureOnScreen(core::NativeWindowHandle hwnd);
    static void ApplyMagneticSnap(core::NativeWindowHandle hwnd, void* rectPtr, int snapThresholdPx = 14);
    static void SetClickThroughLocked(core::NativeWindowHandle hwnd, bool locked);
};

} // namespace lyrx::app
