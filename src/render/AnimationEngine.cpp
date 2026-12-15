#include "render/AnimationEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace lyrx::render {

namespace {

constexpr std::int64_t kInstrumentalGapThresholdMs = 4000;
constexpr float kCrossfadeDurationSec = 0.22f;
constexpr float kSpringStiffness = 190.0f;
constexpr float kSpringDamping = 24.0f;
constexpr float kSpringSettlePosEps = 0.004f;
constexpr float kSpringSettleVelEps = 0.015f;

} // namespace

struct AnimationEngine::Impl {
    core::VisualSettings settings{};
    core::LyricsDocument document{};
    std::int64_t trackDurationMs = 0;
    std::int64_t rawPositionMs = 0;
    core::PlaybackStatus playbackStatus = core::PlaybackStatus::Stopped;

    int activeLineIndex = -1;
    int previousLineIndex = -1;
    float crossfadeProgress = 1.0f;

    float scrollCurrent = 0.0f;
    float scrollTarget = 0.0f;
    float scrollVelocity = 0.0f;
    bool springActive = false;
    bool hasInitializedPosition = false;

    bool inInstrumentalGap = false;
    float dotPhaseSec = 0.0f;

    std::chrono::steady_clock::time_point lastTick{};
    bool hasLastTick = false;

    [[nodiscard]] std::int64_t EffectivePositionMs() const noexcept {
        return std::max<std::int64_t>(0, rawPositionMs + static_cast<std::int64_t>(document.offsetMs));
    }

    void EvaluateTimeline() {
        const auto& lines = document.lines;
        if (lines.empty()) {
            activeLineIndex = -1;
            previousLineIndex = -1;
            inInstrumentalGap = false;
            springActive = false;
            crossfadeProgress = 1.0f;
            return;
        }

        if (document.isEstimatedScroll || document.syncKind == core::LyricsSyncKind::Plain) {
            activeLineIndex = 0;
            previousLineIndex = -1;
            inInstrumentalGap = false;
            crossfadeProgress = 1.0f;
            springActive = false;
            return;
        }

        const std::int64_t pos = EffectivePositionMs();
        int newActive = -1;
        bool newGap = false;

        if (pos < lines.front().startMs) {
            newActive = -1;
            if (lines.front().startMs > kInstrumentalGapThresholdMs) {
                newGap = true;
            }
        } else {
            for (std::size_t i = 0; i < lines.size(); ++i) {
                const auto& line = lines[i];
                const bool hasNext = (i + 1) < lines.size();
                const std::int64_t nextStart = hasNext ? lines[i + 1].startMs : std::numeric_limits<std::int64_t>::max();

                if (pos >= line.startMs && pos < nextStart) {
                    newActive = static_cast<int>(i);
                    if (line.isInstrumental) {
                        newGap = true;
                    } else if (line.endMs > line.startMs && pos >= line.endMs && hasNext) {
                        if ((nextStart - line.endMs) > kInstrumentalGapThresholdMs) {
                            newGap = true;
                        }
                    } else if (line.text.empty() && hasNext && (nextStart - line.startMs) > kInstrumentalGapThresholdMs) {
                        newGap = true;
                    }
                    break;
                }
            }
            if (newActive < 0) {
                newActive = static_cast<int>(lines.size() - 1);
            }
        }

        inInstrumentalGap = newGap;

        if (newActive != activeLineIndex) {
            const int oldActive = activeLineIndex;
            activeLineIndex = newActive;
            const float target = static_cast<float>(std::max(0, activeLineIndex));

            if (!hasInitializedPosition || settings.transitionMode == core::TransitionMode::Instant) {
                previousLineIndex = -1;
                crossfadeProgress = 1.0f;
                scrollCurrent = target;
                scrollTarget = target;
                scrollVelocity = 0.0f;
                springActive = false;
            } else if (settings.transitionMode == core::TransitionMode::Crossfade) {
                previousLineIndex = oldActive;
                crossfadeProgress = 0.0f;
                scrollCurrent = target;
                scrollTarget = target;
                scrollVelocity = 0.0f;
                springActive = false;
            } else { // VerticalSlide
                previousLineIndex = oldActive;
                crossfadeProgress = 0.0f;
                scrollTarget = target;
                springActive = std::abs(scrollTarget - scrollCurrent) > kSpringSettlePosEps;
            }
            hasInitializedPosition = true;
        } else if (!hasInitializedPosition) {
            const float target = static_cast<float>(std::max(0, activeLineIndex));
            scrollCurrent = target;
            scrollTarget = target;
            scrollVelocity = 0.0f;
            springActive = false;
            hasInitializedPosition = true;
        }
    }

    [[nodiscard]] bool HasActiveWordSync() const noexcept {
        if (playbackStatus != core::PlaybackStatus::Playing) {
            return false;
        }
        if (settings.syncGranularity != core::SyncGranularity::WordByWord) {
            return false;
        }
        if (activeLineIndex < 0 || static_cast<std::size_t>(activeLineIndex) >= document.lines.size()) {
            return false;
        }
        const auto& line = document.lines[static_cast<std::size_t>(activeLineIndex)];
        if (line.words.empty() || inInstrumentalGap) {
            return false;
        }
        const std::int64_t pos = EffectivePositionMs();
        const std::int64_t firstStart = line.words.front().startMs;
        const std::int64_t lastEnd = line.words.back().endMs > 0
            ? line.words.back().endMs
            : line.words.back().startMs;
        return pos >= (firstStart - 50) && pos <= (lastEnd + 180);
    }
};

AnimationEngine::AnimationEngine()
    : impl_(std::make_unique<Impl>()) {}

AnimationEngine::~AnimationEngine() = default;

void AnimationEngine::SetVisualSettings(const core::VisualSettings& settings) {
    impl_->settings = settings;
    if (settings.transitionMode == core::TransitionMode::Instant) {
        const float target = static_cast<float>(std::max(0, impl_->activeLineIndex));
        impl_->scrollCurrent = target;
        impl_->scrollTarget = target;
        impl_->scrollVelocity = 0.0f;
        impl_->springActive = false;
        impl_->crossfadeProgress = 1.0f;
    }
}

void AnimationEngine::SetLyricsDocument(const core::LyricsDocument& document) {
    const bool sameTrack = (!document.trackKey.empty() && document.trackKey == impl_->document.trackKey &&
                            document.lines.size() == impl_->document.lines.size());
    impl_->document = document;
    if (!sameTrack) {
        impl_->activeLineIndex = -1;
        impl_->previousLineIndex = -1;
        impl_->crossfadeProgress = 1.0f;
        impl_->scrollCurrent = 0.0f;
        impl_->scrollTarget = 0.0f;
        impl_->scrollVelocity = 0.0f;
        impl_->springActive = false;
        impl_->hasInitializedPosition = false;
    }
    impl_->EvaluateTimeline();
}

void AnimationEngine::SetTrackDurationMs(std::int64_t durationMs) {
    impl_->trackDurationMs = std::max<std::int64_t>(0, durationMs);
}

void AnimationEngine::UpdatePlaybackClock(std::int64_t positionMs, core::PlaybackStatus status) {
    impl_->rawPositionMs = std::max<std::int64_t>(0, positionMs);
    impl_->playbackStatus = status;
    impl_->EvaluateTimeline();
}

void AnimationEngine::AdvanceFrame() {
    const auto now = std::chrono::steady_clock::now();
    float dt = 1.0f / 60.0f;
    if (impl_->hasLastTick) {
        dt = std::chrono::duration<float>(now - impl_->lastTick).count();
        dt = std::clamp(dt, 0.001f, 0.05f);
    }
    impl_->lastTick = now;
    impl_->hasLastTick = true;

    if (impl_->crossfadeProgress < 1.0f) {
        impl_->crossfadeProgress = std::min(1.0f, impl_->crossfadeProgress + dt / kCrossfadeDurationSec);
        if (impl_->crossfadeProgress >= 1.0f) {
            impl_->previousLineIndex = -1;
        }
    }

    if (impl_->springActive) {
        const float disp = impl_->scrollCurrent - impl_->scrollTarget;
        const float accel = -kSpringStiffness * disp - kSpringDamping * impl_->scrollVelocity;
        impl_->scrollVelocity += accel * dt;
        impl_->scrollCurrent += impl_->scrollVelocity * dt;

        if (std::abs(impl_->scrollTarget - impl_->scrollCurrent) < kSpringSettlePosEps &&
            std::abs(impl_->scrollVelocity) < kSpringSettleVelEps) {
            impl_->scrollCurrent = impl_->scrollTarget;
            impl_->scrollVelocity = 0.0f;
            impl_->springActive = false;
        }
    }

    if (impl_->inInstrumentalGap && impl_->playbackStatus == core::PlaybackStatus::Playing) {
        impl_->dotPhaseSec += dt;
        if (impl_->dotPhaseSec > 1000.0f) {
            impl_->dotPhaseSec = std::fmod(impl_->dotPhaseSec, 6.2831853f);
        }
    }
}

FrameAnimationState AnimationEngine::GetFrameState() const {
    FrameAnimationState state{};
    state.effectivePositionMs = impl_->EffectivePositionMs();
    state.activeLineIndex = impl_->activeLineIndex;
    state.previousLineIndex = impl_->previousLineIndex;
    state.crossfadeProgress = impl_->crossfadeProgress;
    state.scrollLinePosition = impl_->scrollCurrent;
    state.inInstrumentalGap = impl_->inInstrumentalGap;
    state.isEstimatedScroll =
        impl_->document.isEstimatedScroll ||
        (impl_->document.syncKind == core::LyricsSyncKind::Plain && !impl_->document.lines.empty());
    if (state.isEstimatedScroll && impl_->trackDurationMs > 0) {
        state.estimatedScrollProgress = std::clamp(
            static_cast<float>(state.effectivePositionMs) / static_cast<float>(impl_->trackDurationMs),
            0.0f,
            1.0f);
    }
    state.isTransitioning = (impl_->crossfadeProgress < 1.0f) || impl_->springActive;

    for (std::size_t i = 0; i < 3; ++i) {
        const float wave = 0.5f + 0.5f * std::sin(impl_->dotPhaseSec * 2.6f - static_cast<float>(i) * 0.85f);
        state.breathingDots[i].alpha = 0.28f + 0.68f * wave;
        state.breathingDots[i].scale = 0.78f + 0.34f * wave;
    }

    return state;
}

bool AnimationEngine::NeedsContinuousAnimation() const {
    if (impl_->crossfadeProgress < 1.0f || impl_->springActive) {
        return true;
    }
    if (impl_->playbackStatus != core::PlaybackStatus::Playing) {
        return false;
    }
    if (impl_->document.lines.empty()) {
        return false;
    }
    if (impl_->inInstrumentalGap) {
        return true;
    }
    if ((impl_->document.isEstimatedScroll || impl_->document.syncKind == core::LyricsSyncKind::Plain) &&
        impl_->trackDurationMs > 0) {
        return true;
    }
    if (impl_->HasActiveWordSync()) {
        return true;
    }
    return false;
}

std::int64_t AnimationEngine::GetNextWakeDelayMs() const {
    if (impl_->playbackStatus != core::PlaybackStatus::Playing || impl_->document.lines.empty()) {
        return -1;
    }
    if (NeedsContinuousAnimation()) {
        return 16;
    }
    const std::int64_t pos = impl_->EffectivePositionMs();
    for (const auto& line : impl_->document.lines) {
        if (line.startMs > pos) {
            return std::max<std::int64_t>(16, line.startMs - pos);
        }
    }
    return -1;
}

} // namespace lyrx::render
