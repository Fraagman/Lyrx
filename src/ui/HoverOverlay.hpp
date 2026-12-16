#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <functional>
#include <memory>

namespace lyrx::ui {

class HoverOverlay {
public:
    struct Callbacks {
        std::function<void()> onPrevious;
        std::function<void()> onPlayPause;
        std::function<void()> onNext;
        std::function<void(std::int32_t deltaMs)> onAdjustOffset;
        std::function<void(float deltaSpeed)> onAdjustScrollSpeed;
        std::function<void()> onOpenTapToSync;
        std::function<void()> onCycleAltLyrics;
        std::function<void(bool hovered)> onHoverStateChanged;
    };

    HoverOverlay();
    ~HoverOverlay();

    HoverOverlay(const HoverOverlay&) = delete;
    HoverOverlay& operator=(const HoverOverlay&) = delete;

    bool Initialize(core::NativeWindowHandle ownerHwnd, Callbacks callbacks);
    void Shutdown();

    void SetEnabled(bool enabled);
    void SetClickThroughLocked(bool locked);
    void SetMainWindowHovered(bool hovered);
    void UpdateAnchorRect(const core::RectF& ownerScreenRectPx, float dpiScale);

    void SetTrackInfo(const core::MediaTrackInfo& track, core::PlaybackStatus status);
    void SetLyricsMeta(std::int32_t offsetMs,
                       std::size_t alternateCount,
                       bool isPlainEstimated = false,
                       float scrollSpeedMultiplier = 1.0f);
    void RefreshTheme();

    [[nodiscard]] bool IsHovered() const noexcept;
    [[nodiscard]] core::NativeWindowHandle GetHwnd() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::ui
