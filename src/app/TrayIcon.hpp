#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <functional>
#include <memory>

namespace lyrx::app {

class TrayIcon {
public:
    static constexpr std::uint32_t kCallbackMessage = 0x8002; // WM_APP + 2

    struct Callbacks {
        std::function<void(int screenX, int screenY)> onOpenFlyout;
        std::function<void()> onOpenSettings;
    };

    TrayIcon();
    ~TrayIcon();

    TrayIcon(const TrayIcon&) = delete;
    TrayIcon& operator=(const TrayIcon&) = delete;

    bool Initialize(core::NativeWindowHandle ownerHwnd, Callbacks callbacks);
    void Shutdown();

    void RefreshThemeIcon();
    void RecreateOnTaskbarRestart();
    void UpdateTooltip(const std::wstring& tip);

    bool HandleMessage(std::uint32_t msg, std::uintptr_t wParam, std::intptr_t lParam);
    [[nodiscard]] std::uint32_t GetTaskbarCreatedMessageId() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::app
