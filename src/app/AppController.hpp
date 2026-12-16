#pragma once

#include "app/TrayIcon.hpp"
#include "app/UiDispatcher.hpp"
#include "core/Interfaces.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <memory>
#include <string>

namespace lyrx::app {

class AppWindow;

class AppController final
    : public core::IMediaObserver,
      public core::ILyricsObserver {
public:
    AppController(UiDispatcher& dispatcher, AppWindow& window);
    ~AppController() override;

    AppController(const AppController&) = delete;
    AppController& operator=(const AppController&) = delete;

    void Initialize();
    void Shutdown();

    // IMediaObserver
    void OnTrackChanged(const core::MediaTrackInfo& track) override;
    void OnTimelineChanged(const core::TimelineState& timeline) override;

    // ILyricsObserver
    void OnLyricsReady(const core::LyricsDocument& document) override;
    void OnLyricsStatusChanged(const std::string& trackKey, bool loading, const std::string& statusTag) override;

    // Window & Input Events
    void OnRenderTick();
    void OnForegroundOrDesktopChanged();
    void OnPauseAutoHideTimerFired();
    void OnWindowMovedOrResized();
    void OnWindowHoverChanged(bool hovered);
    void OnOpenContextFlyout(int screenX, int screenY);
    void OnOpenSettings();
    void OnSystemThemeChanged();
    void OnDisplayChanged();
    void OnActivateFromSecondInstance();

    bool HandleWarpMouseDown(core::Vec2 dipPoint);
    bool HandleWarpMouseMove(core::Vec2 dipPoint);
    bool HandleWarpMouseUp(core::Vec2 dipPoint);
    bool HandleWarpKeyDown(std::uint32_t virtualKey);
    bool HandlePlainLineClick(core::Vec2 dipPoint);
    bool OnMouseWheel(int lineDelta);

    static bool EvaluateFirstRunIntroTransition(core::AppConfig& config);

    [[nodiscard]] bool IsClickThroughLocked() const noexcept;
    [[nodiscard]] bool IsWarpAlignActive() const noexcept;
    [[nodiscard]] core::ZOrderMode GetZOrderMode() const noexcept;
    [[nodiscard]] bool NeedsContinuousRender() const;
    [[nodiscard]] std::int64_t GetNextWakeDelayMs() const;

    bool HandleTrayMessage(std::uint32_t msg, std::uintptr_t wParam, std::intptr_t lParam);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::app
