#pragma once

#include "core/Types.hpp"

namespace lyrx::app {

class FullscreenDetector {
public:
    [[nodiscard]] static bool IsFullscreenAppActive(core::NativeWindowHandle ignoreHwnd = 0);
    [[nodiscard]] static bool IsRectCoveringMonitor(
        const core::RectF& windowRect,
        const core::RectF& monitorRect) noexcept;
};

} // namespace lyrx::app
