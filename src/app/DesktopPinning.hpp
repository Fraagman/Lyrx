#pragma once

#include "core/Types.hpp"

namespace lyrx::app {

class DesktopPinning {
public:
    static void ApplyZOrder(core::NativeWindowHandle hwnd, core::ZOrderMode mode);
    static void HandleWindowPosChanging(core::NativeWindowHandle hwnd, core::ZOrderMode mode, void* windowPosPtr);
    static void EnsureDesktopLayerVisible(core::NativeWindowHandle hwnd, core::ZOrderMode mode);
    [[nodiscard]] static bool IsShowDesktopActive() noexcept;
};

} // namespace lyrx::app
