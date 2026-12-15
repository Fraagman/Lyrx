#pragma once

#include "app/UiDispatcher.hpp"
#include "core/Result.hpp"
#include "core/Types.hpp"
#include "render/D2DWindowRenderer.hpp"

#include <cstdint>
#include <memory>

namespace lyrx::app {

class AppController;

class AppWindow {
public:
    AppWindow(UiDispatcher& dispatcher, render::D2DWindowRenderer& renderer);
    ~AppWindow();

    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;

    void AttachController(AppController* controller);
    core::Result<void> CreateAndShow(std::uint32_t activateMsgId);
    int RunMessageLoop();

    void UpdateTimerState();
    void SchedulePauseAutoHideTimer(std::uint32_t delayMs);
    void CancelPauseAutoHideTimer();
    void SetOverlayVisible(bool visible);

    [[nodiscard]] core::NativeWindowHandle GetHwnd() const noexcept;
    [[nodiscard]] float GetDpiScale() const noexcept;
    [[nodiscard]] render::D2DWindowRenderer& GetRenderer() noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::app
