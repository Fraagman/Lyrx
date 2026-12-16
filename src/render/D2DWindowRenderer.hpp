#pragma once

#include "core/Interfaces.hpp"

#include <cstdint>
#include <functional>
#include <memory>

namespace lyrx::render {

class D2DWindowRenderer final : public core::IRenderer {
public:
    D2DWindowRenderer();
    ~D2DWindowRenderer() override;

    D2DWindowRenderer(const D2DWindowRenderer&) = delete;
    D2DWindowRenderer& operator=(const D2DWindowRenderer&) = delete;

    core::Result<void> Initialize(
        core::NativeWindowHandle hwnd,
        std::uint32_t width,
        std::uint32_t height,
        float dpiScale) override;
    void Shutdown() override;
    core::Result<void> Resize(std::uint32_t width, std::uint32_t height, float dpiScale) override;

    void SetVisualSettings(const core::VisualSettings& settings) override;
    void SetTrackContext(const core::MediaTrackInfo& track) override;
    void SetLyricsDocument(const core::LyricsDocument& document) override;
    void UpdatePlaybackClock(std::int64_t positionMs, core::PlaybackStatus status) override;
    void SetIdlePreview(bool active) override;
    void SetWarpEditMode(bool active) override;
    [[nodiscard]] int HitTestWarpCorner(core::Vec2 point) const override;
    void DragWarpCorner(int cornerIndex, core::Vec2 point) override;

    core::Result<void> RenderFrame() override;
    [[nodiscard]] bool NeedsContinuousAnimation() const override;
    [[nodiscard]] std::int64_t GetNextWakeDelayMs() const;

    // Live Re-Anchor helpers for plain-text estimated scroll.
    bool ReAnchorPlainAtPoint(core::Vec2 dipPoint);
    void NudgePlainAnchor(int deltaLines);

    // Smooth overlay fade-out / fade-in for auto-hide when paused.
    void SetFadeTarget(float targetOpacity, std::function<void()> onFadedOut = {});
    [[nodiscard]] float GetCurrentOverlayOpacity() const noexcept;

    // Optional helpers for interactive 3D warp alignment HUD controls.
    void EndWarpCornerDrag();
    [[nodiscard]] int HitTestWarpHudButton(core::Vec2 point) const;
    void ResetWarpFlat();
    void SnapWarpEdges();
    void CancelWarpEdit();
    [[nodiscard]] const core::VisualSettings& GetVisualSettings() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
