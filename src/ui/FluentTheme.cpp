#include "ui/FluentTheme.hpp"

#include "core/Logger.hpp"

#include <windows.h>
#include <dwmapi.h>

#include <algorithm>
#include <cstdint>

namespace lyrx::ui {

namespace {

constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwaSystemBackdropType = 38;
constexpr int kDwmwcpRound = 2;
constexpr int kDwmsbtMainWindow = 2;      // Mica
constexpr int kDwmsbtTransientWindow = 3; // Acrylic

bool ReadPersonalizeDword(const wchar_t* valueName, DWORD defaultValue, DWORD& outValue) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
            0,
            KEY_READ,
            &key) != ERROR_SUCCESS) {
        outValue = defaultValue;
        return false;
    }

    DWORD data = defaultValue;
    DWORD size = sizeof(data);
    DWORD type = 0;
    const LSTATUS status = RegQueryValueExW(
        key,
        valueName,
        nullptr,
        &type,
        reinterpret_cast<LPBYTE>(&data),
        &size);
    RegCloseKey(key);

    if (status == ERROR_SUCCESS && type == REG_DWORD) {
        outValue = data;
        return true;
    }
    outValue = defaultValue;
    return false;
}

bool IsWindows11OrNewer() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
            0,
            KEY_READ,
            &key) != ERROR_SUCCESS) {
        return false;
    }

    wchar_t buildBuf[32]{};
    DWORD size = sizeof(buildBuf);
    DWORD type = 0;
    const LSTATUS status = RegQueryValueExW(
        key,
        L"CurrentBuildNumber",
        nullptr,
        &type,
        reinterpret_cast<LPBYTE>(buildBuf),
        &size);
    RegCloseKey(key);

    if (status == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        const long build = _wtol(buildBuf);
        return build >= 22000;
    }
    return false;
}

bool IsWindows11_22H2OrNewer() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(
            HKEY_LOCAL_MACHINE,
            L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
            0,
            KEY_READ,
            &key) != ERROR_SUCCESS) {
        return false;
    }

    wchar_t buildBuf[32]{};
    DWORD size = sizeof(buildBuf);
    DWORD type = 0;
    const LSTATUS status = RegQueryValueExW(
        key,
        L"CurrentBuildNumber",
        nullptr,
        &type,
        reinterpret_cast<LPBYTE>(buildBuf),
        &size);
    RegCloseKey(key);

    if (status == ERROR_SUCCESS && (type == REG_SZ || type == REG_EXPAND_SZ)) {
        const long build = _wtol(buildBuf);
        return build >= 22621;
    }
    return false;
}

} // namespace

bool FluentTheme::IsSystemDarkMode() {
    DWORD appsUseLightTheme = 0;
    ReadPersonalizeDword(L"AppsUseLightTheme", 0, appsUseLightTheme);
    return appsUseLightTheme == 0;
}

bool FluentTheme::IsSystemTaskbarLight() {
    DWORD systemUsesLightTheme = 0;
    ReadPersonalizeDword(L"SystemUsesLightTheme", 0, systemUsesLightTheme);
    return systemUsesLightTheme != 0;
}

core::ColorRgba FluentTheme::QuerySystemAccentColor(bool darkMode) {
    DWORD colorization = 0;
    BOOL opaque = FALSE;
    if (SUCCEEDED(DwmGetColorizationColor(&colorization, &opaque))) {
        const float r = static_cast<float>((colorization >> 16) & 0xFF) / 255.0f;
        const float g = static_cast<float>((colorization >> 8) & 0xFF) / 255.0f;
        const float b = static_cast<float>(colorization & 0xFF) / 255.0f;
        // Keep legible contrast in Fluent Dark / Light.
        if (darkMode) {
            return {
                std::min(1.0f, r * 0.72f + 0.28f),
                std::min(1.0f, g * 0.72f + 0.28f),
                std::min(1.0f, b * 0.72f + 0.28f),
                1.0f
            };
        }
        return {
            r * 0.85f,
            g * 0.85f,
            b * 0.85f,
            1.0f
        };
    }

    return darkMode
               ? core::ColorRgba{0.376f, 0.804f, 1.0f, 1.0f}
               : core::ColorRgba{0.0f, 0.373f, 0.722f, 1.0f};
}

FluentPalette FluentTheme::BuildPalette(bool darkMode) {
    FluentPalette p;
    p.isDark = darkMode;
    p.accent = QuerySystemAccentColor(darkMode);

    if (darkMode) {
        p.windowBackdrop = {0.125f, 0.125f, 0.125f, 0.86f}; // #202020 fallback
        p.navRailBg = {0.09f, 0.09f, 0.10f, 0.45f};
        p.cardBg = {1.0f, 1.0f, 1.0f, 0.048f};
        p.cardHoverBg = {1.0f, 1.0f, 1.0f, 0.075f};
        p.cardBorder = {1.0f, 1.0f, 1.0f, 0.075f};
        p.textPrimary = {1.0f, 1.0f, 1.0f, 0.96f};
        p.textSecondary = {1.0f, 1.0f, 1.0f, 0.62f};
        p.controlFill = {1.0f, 1.0f, 1.0f, 0.07f};
        p.controlBorder = {1.0f, 1.0f, 1.0f, 0.14f};
    } else {
        p.windowBackdrop = {0.953f, 0.953f, 0.953f, 0.88f}; // #F3F3F3 fallback
        p.navRailBg = {0.92f, 0.92f, 0.94f, 0.45f};
        p.cardBg = {1.0f, 1.0f, 1.0f, 0.72f};
        p.cardHoverBg = {1.0f, 1.0f, 1.0f, 0.88f};
        p.cardBorder = {0.0f, 0.0f, 0.0f, 0.075f};
        p.textPrimary = {0.08f, 0.08f, 0.09f, 0.94f};
        p.textSecondary = {0.08f, 0.08f, 0.09f, 0.58f};
        p.controlFill = {0.0f, 0.0f, 0.0f, 0.05f};
        p.controlBorder = {0.0f, 0.0f, 0.0f, 0.12f};
    }
    return p;
}

bool FluentTheme::ApplyWindowBackdrop(core::NativeWindowHandle handle, bool darkMode, bool transientAcrylic) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (hwnd == nullptr) {
        return false;
    }

    const BOOL dark = darkMode ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));

    if (IsWindows11OrNewer()) {
        const int cornerPref = kDwmwcpRound;
        DwmSetWindowAttribute(hwnd, kDwmwaWindowCornerPreference, &cornerPref, sizeof(cornerPref));
    }

    if (IsWindows11_22H2OrNewer()) {
        const int backdropType = transientAcrylic ? kDwmsbtTransientWindow : kDwmsbtMainWindow;
        const HRESULT hr = DwmSetWindowAttribute(hwnd, kDwmwaSystemBackdropType, &backdropType, sizeof(backdropType));
        if (SUCCEEDED(hr)) {
            return true;
        }
        core::Logger::LogHr(core::LogLevel::Debug, "FluentTheme", "DWMWA_SYSTEMBACKDROP_TYPE", hr);
    }
    return false;
}

void FluentTheme::ExtendFrameForTransparentSwapChain(core::NativeWindowHandle handle) {
    HWND hwnd = reinterpret_cast<HWND>(handle);
    if (hwnd == nullptr) {
        return;
    }
    const MARGINS margins{-1, -1, -1, -1};
    DwmExtendFrameIntoClientArea(hwnd, &margins);
}

} // namespace lyrx::ui
