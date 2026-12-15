#pragma once

#include "core/Types.hpp"

namespace lyrx::ui {

struct FluentPalette {
    bool isDark = true;
    core::ColorRgba windowBackdrop{0.125f, 0.125f, 0.125f, 0.88f};
    core::ColorRgba navRailBg{0.105f, 0.105f, 0.115f, 0.55f};
    core::ColorRgba cardBg{1.0f, 1.0f, 1.0f, 0.045f};
    core::ColorRgba cardHoverBg{1.0f, 1.0f, 1.0f, 0.075f};
    core::ColorRgba cardBorder{1.0f, 1.0f, 1.0f, 0.075f};
    core::ColorRgba textPrimary{1.0f, 1.0f, 1.0f, 0.96f};
    core::ColorRgba textSecondary{1.0f, 1.0f, 1.0f, 0.64f};
    core::ColorRgba accent{0.376f, 0.804f, 1.0f, 1.0f};
    core::ColorRgba controlFill{1.0f, 1.0f, 1.0f, 0.08f};
    core::ColorRgba controlBorder{1.0f, 1.0f, 1.0f, 0.14f};
};

class FluentTheme {
public:
    [[nodiscard]] static bool IsSystemDarkMode();
    [[nodiscard]] static bool IsSystemTaskbarLight();
    [[nodiscard]] static core::ColorRgba QuerySystemAccentColor(bool darkMode);
    [[nodiscard]] static FluentPalette BuildPalette(bool darkMode);

    // Applies Windows 11 Mica/Acrylic backdrop, rounded corners, and dark titlebar with Win10 fallback.
    static bool ApplyWindowBackdrop(core::NativeWindowHandle hwnd, bool darkMode, bool transientAcrylic);
    static void ExtendFrameForTransparentSwapChain(core::NativeWindowHandle hwnd);
};

} // namespace lyrx::ui
