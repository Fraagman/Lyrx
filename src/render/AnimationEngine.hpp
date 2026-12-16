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
    float transitionProgress = 1.0f;
    float scrollLinePosition = 0.0f;
    bool inInstrumentalGap = false;
    std::array<BreathingDotState, 3> breathingDots{};
    std::array<float, 4> equalizerBars{0.4f, 0.7f, 0.5f, 0.8f};
    float pulsePhase = 0.0f;
    bool isEstimatedScroll = false;
    int estimatedCurrentLineIndex = 0;
    float estimatedLineFraction = 0.0f;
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

    // Live Re-Anchor for plain-text estimated scroll: anchors `lineIndex` to `currentPosMs`
    // and paces all remaining lines from there.
    void ReAnchorPlainAtLine(int lineIndex, std::int64_t currentPosMs);
    void NudgePlainAnchor(int deltaLines, std::int64_t currentPosMs);
    [[nodiscard]] int GetCurrentPlainLineIndex() const noexcept;

    // Advances spring physics, transition progress, and indicator phases.
    void AdvanceFrame();

    [[nodiscard]] FrameAnimationState GetFrameState() const;
    [[nodiscard]] bool NeedsContinuousAnimation() const;
    [[nodiscard]] std::int64_t GetNextWakeDelayMs() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
