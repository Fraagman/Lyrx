#pragma once

#include "core/Types.hpp"

#include <array>
#include <cstdint>
#include <memory>

namespace lyrx::render {

struct BreathingDotState {
    float alpha = 0.5f;
    float scale = 1.0f;
};

struct FrameAnimationState {
    std::int64_t effectivePositionMs = 0;
    int activeLineIndex = -1;
    int previousLineIndex = -1;
    float crossfadeProgress = 1.0f;
    float scrollLinePosition = 0.0f;
    bool inInstrumentalGap = false;
    std::array<BreathingDotState, 3> breathingDots{};
    bool isEstimatedScroll = false;
    float estimatedScrollProgress = 0.0f;
    bool isTransitioning = false;
};

class AnimationEngine {
public:
    AnimationEngine();
    ~AnimationEngine();

    AnimationEngine(const AnimationEngine&) = delete;
    AnimationEngine& operator=(const AnimationEngine&) = delete;

    void SetVisualSettings(const core::VisualSettings& settings);
    void SetLyricsDocument(const core::LyricsDocument& document);
    void SetTrackDurationMs(std::int64_t durationMs);
    void UpdatePlaybackClock(std::int64_t positionMs, core::PlaybackStatus status);

    // Advances spring physics, crossfade, and breathing-dot phase using monotonic clock delta.
    void AdvanceFrame();

    [[nodiscard]] FrameAnimationState GetFrameState() const;
    [[nodiscard]] bool NeedsContinuousAnimation() const;
    [[nodiscard]] std::int64_t GetNextWakeDelayMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
