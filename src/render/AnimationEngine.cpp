#include "render/AnimationEngine.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <vector>

namespace lyrx::render {

namespace {

constexpr std::int64_t kInstrumentalGapThresholdMs = 4000;
constexpr float kTransitionDurationSec = 0.26f;
constexpr float kSlideStiffness = 190.0f;
constexpr float kSlideDamping = 24.0f;
constexpr float kBounceStiffness = 230.0f;
constexpr float kBounceDamping = 14.5f;
constexpr float kSpringSettlePosEps = 0.004f;
constexpr float kSpringSettleVelEps = 0.015f;

double CountNonWhitespaceChars(std::string_view sv) noexcept {
    std::size_t count = 0;
    for (unsigned char ch : sv) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            ++count;
        }
    }
    return std::max(4.0, static_cast<double>(count));
}

bool IsSlideTransition(core::TransitionMode mode) noexcept {
    return mode == core::TransitionMode::VerticalSlide ||
           mode == core::TransitionMode::SpringBounce;
}

} // namespace

struct AnimationEngine::Impl {
    core::VisualSettings settings{};
    core::LyricsDocument document{};
    std::int64_t trackDurationMs = 0;
    std::int64_t rawPositionMs = 0;
    core::PlaybackStatus playbackStatus = core::PlaybackStatus::Stopped;

    int activeLineIndex = -1;
    int previousLineIndex = -1;
    float transitionProgress = 1.0f;

    float scrollCurrent = 0.0f;
    float scrollTarget = 0.0f;
    float scrollVelocity = 0.0f;
    bool springActive = false;
    bool hasInitializedPosition = false;

    // Plain-text weighted schedule + optional live re-anchor state
    struct PlainWindow {
        std::int64_t startMs = 0;
        std::int64_t endMs = 0;
    };
    std::vector<PlainWindow> plainSchedule;
    int plainAnchorLineIndex = -1;
    std::int64_t plainAnchorPosMs = 0;
    int estimatedCurrentLine = 0;
    float estimatedLineFrac = 0.0f;
    float estimatedTotalProgress = 0.0f;

    bool inInstrumentalGap = false;
    float indicatorPhaseSec = 0.0f;

    std::chrono::steady_clock::time_point lastTick{};
    bool hasLastTick = false;

    [[nodiscard]] std::int64_t EffectivePositionMs() const noexcept {
        return std::max<std::int64_t>(0, rawPositionMs + static_cast<std::int64_t>(document.offsetMs));
    }

    [[nodiscard]] std::int64_t ResolveEffectiveDurationMs() const noexcept {
        if (trackDurationMs > 0) {
            return trackDurationMs;
        }
        if (document.durationMs > 0) {
            return document.durationMs;
        }
        return std::max<std::int64_t>(
            45000,
            static_cast<std::int64_t>(document.lines.size()) * 4200);
    }

    void RebuildPlainSchedule() {
        const auto& lines = document.lines;
        plainSchedule.clear();
        if (lines.empty()) {
            return;
        }
        plainSchedule.resize(lines.size());

        const std::int64_t totalDurMs = ResolveEffectiveDurationMs();
        const double totalDurD = static_cast<double>(totalDurMs);
        const float speed = std::clamp(document.scrollSpeedMultiplier, 0.5f, 2.0f);

        const int anchorIdx = (plainAnchorLineIndex >= 0 && plainAnchorLineIndex < static_cast<int>(lines.size()))
                                  ? plainAnchorLineIndex
                                  : 0;
        const bool hasAnchor = (plainAnchorLineIndex >= 0 && plainAnchorLineIndex < static_cast<int>(lines.size()));

        const double introMs = totalDurD * 0.10;
        const double outroMs = totalDurD * 0.08;
        const double baseStartMs = hasAnchor ? static_cast<double>(std::max<std::int64_t>(0, plainAnchorPosMs)) : introMs;
        const double baseEndMs = std::max(baseStartMs + 1000.0, totalDurD - outroMs);
        const double rawWindowMs = baseEndMs - baseStartMs;
        const double pacedWindowMs = std::max(800.0, rawWindowMs / static_cast<double>(speed));

        const double rawPauseMs = std::clamp(totalDurD * 0.045, 8000.0, 12000.0) / static_cast<double>(speed);
        std::size_t breakCount = 0;
        for (std::size_t i = static_cast<std::size_t>(anchorIdx) + 1; i < lines.size(); ++i) {
            if (lines[i].hasStanzaBreakBefore) {
                ++breakCount;
            }
        }

        const double maxPauseBudgetMs = pacedWindowMs * 0.45;
        const double perBreakPauseMs = (breakCount > 0 && static_cast<double>(breakCount) * rawPauseMs > maxPauseBudgetMs)
                                           ? (maxPauseBudgetMs / static_cast<double>(breakCount))
                                           : rawPauseMs;
        const double linesBudgetMs = std::max(400.0, pacedWindowMs - static_cast<double>(breakCount) * perBreakPauseMs);

        double tailWeight = 0.0;
        std::vector<double> weights(lines.size(), 4.0);
        for (std::size_t i = 0; i < lines.size(); ++i) {
            weights[i] = CountNonWhitespaceChars(lines[i].text);
            if (static_cast<int>(i) >= anchorIdx) {
                tailWeight += weights[i];
            }
        }
        if (tailWeight <= 0.0) {
            tailWeight = 1.0;
        }

        // Fill lines before anchor smoothly from 0..baseStartMs if anchored mid-song.
        if (anchorIdx > 0) {
            double preWeight = 0.0;
            for (int i = 0; i < anchorIdx; ++i) {
                preWeight += weights[static_cast<std::size_t>(i)];
            }
            preWeight = std::max(1.0, preWeight);
            double preCursor = std::min(introMs, baseStartMs * 0.25);
            const double preSpan = std::max(100.0, baseStartMs - preCursor);
            for (int i = 0; i < anchorIdx; ++i) {
                const double span = (weights[static_cast<std::size_t>(i)] / preWeight) * preSpan;
                plainSchedule[static_cast<std::size_t>(i)].startMs = static_cast<std::int64_t>(std::llround(preCursor));
                preCursor += span;
                plainSchedule[static_cast<std::size_t>(i)].endMs = std::max(
                    plainSchedule[static_cast<std::size_t>(i)].startMs + 100,
                    static_cast<std::int64_t>(std::llround(preCursor)));
            }
        }

        double cursorMs = baseStartMs;
        for (std::size_t i = static_cast<std::size_t>(anchorIdx); i < lines.size(); ++i) {
            if (static_cast<int>(i) > anchorIdx && lines[i].hasStanzaBreakBefore) {
                cursorMs += perBreakPauseMs;
            }
            const double lineDurMs = (weights[i] / tailWeight) * linesBudgetMs;
            plainSchedule[i].startMs = static_cast<std::int64_t>(std::llround(cursorMs));
            cursorMs += lineDurMs;
            plainSchedule[i].endMs = std::max(
                plainSchedule[i].startMs + 200,
                static_cast<std::int64_t>(std::llround(cursorMs)));
        }
    }

    void EvaluatePlainTimeline() {
        const auto& lines = document.lines;
        if (lines.empty()) {
            estimatedCurrentLine = 0;
            estimatedLineFrac = 0.0f;
            estimatedTotalProgress = 0.0f;
            return;
        }
        if (plainSchedule.size() != lines.size()) {
            RebuildPlainSchedule();
        }

        const std::int64_t pos = EffectivePositionMs();
        if (pos <= plainSchedule.front().startMs) {
            estimatedCurrentLine = 0;
            estimatedLineFrac = 0.0f;
            estimatedTotalProgress = 0.0f;
            activeLineIndex = 0;
            return;
        }
        if (pos >= plainSchedule.back().endMs) {
            estimatedCurrentLine = static_cast<int>(lines.size() - 1);
            estimatedLineFrac = 1.0f;
            estimatedTotalProgress = 1.0f;
            activeLineIndex = estimatedCurrentLine;
            return;
        }

        for (std::size_t i = 0; i < plainSchedule.size(); ++i) {
            const auto& win = plainSchedule[i];
            const std::int64_t nextStart = (i + 1 < plainSchedule.size())
                                               ? plainSchedule[i + 1].startMs
                                               : win.endMs;
            if (pos >= win.startMs && pos < nextStart) {
                estimatedCurrentLine = static_cast<int>(i);
                const std::int64_t activeSpan = std::max<std::int64_t>(1, win.endMs - win.startMs);
                estimatedLineFrac = std::clamp(
                    static_cast<float>(pos - win.startMs) / static_cast<float>(activeSpan),
                    0.0f,
                    1.0f);
                estimatedTotalProgress = (static_cast<float>(i) + estimatedLineFrac) /
                                         static_cast<float>(lines.size());
                activeLineIndex = estimatedCurrentLine;
                return;
            }
        }

        estimatedCurrentLine = static_cast<int>(lines.size() - 1);
        estimatedLineFrac = 1.0f;
        estimatedTotalProgress = 1.0f;
        activeLineIndex = estimatedCurrentLine;
    }

    void EvaluateTimeline() {
        const auto& lines = document.lines;
        if (lines.empty()) {
            activeLineIndex = -1;
            previousLineIndex = -1;
            inInstrumentalGap = false;
            springActive = false;
            transitionProgress = 1.0f;
            return;
        }

        if (document.isEstimatedScroll || document.syncKind == core::LyricsSyncKind::Plain) {
            previousLineIndex = -1;
            inInstrumentalGap = false;
            transitionProgress = 1.0f;
            springActive = false;
            EvaluatePlainTimeline();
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
                transitionProgress = 1.0f;
                scrollCurrent = target;
                scrollTarget = target;
                scrollVelocity = 0.0f;
                springActive = false;
            } else if (IsSlideTransition(settings.transitionMode)) {
                previousLineIndex = oldActive;
                transitionProgress = 0.0f;
                scrollTarget = target;
                springActive = std::abs(scrollTarget - scrollCurrent) > kSpringSettlePosEps;
            } else {
                // Crossfade, BlurFade, ScalePop, HorizontalWipe
                previousLineIndex = oldActive;
                transitionProgress = 0.0f;
                scrollCurrent = target;
                scrollTarget = target;
                scrollVelocity = 0.0f;
                springActive = false;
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
        impl_->transitionProgress = 1.0f;
    }
}

void AnimationEngine::SetLyricsDocument(const core::LyricsDocument& document) {
    const bool sameTrack = (!document.trackKey.empty() && document.trackKey == impl_->document.trackKey &&
                            document.lines.size() == impl_->document.lines.size() &&
                            document.syncKind == impl_->document.syncKind);
    impl_->document = document;
    if (!sameTrack) {
        impl_->activeLineIndex = -1;
        impl_->previousLineIndex = -1;
        impl_->transitionProgress = 1.0f;
        impl_->scrollCurrent = 0.0f;
        impl_->scrollTarget = 0.0f;
        impl_->scrollVelocity = 0.0f;
        impl_->springActive = false;
        impl_->hasInitializedPosition = false;
        impl_->plainAnchorLineIndex = -1;
        impl_->plainAnchorPosMs = 0;
    }
    impl_->RebuildPlainSchedule();
    impl_->EvaluateTimeline();
}

void AnimationEngine::SetTrackDurationMs(std::int64_t durationMs) {
    const std::int64_t safeDur = std::max<std::int64_t>(0, durationMs);
    if (safeDur == impl_->trackDurationMs) {
        return;
    }
    impl_->trackDurationMs = safeDur;
    impl_->RebuildPlainSchedule();
    impl_->EvaluateTimeline();
}

void AnimationEngine::UpdatePlaybackClock(std::int64_t positionMs, core::PlaybackStatus status) {
    impl_->rawPositionMs = std::max<std::int64_t>(0, positionMs);
    impl_->playbackStatus = status;
    impl_->EvaluateTimeline();
}

void AnimationEngine::ReAnchorPlainAtLine(int lineIndex, std::int64_t currentPosMs) {
    if (impl_->document.lines.empty()) {
        return;
    }
    const int clampedIdx = std::clamp(lineIndex, 0, static_cast<int>(impl_->document.lines.size()) - 1);
    impl_->plainAnchorLineIndex = clampedIdx;
    impl_->plainAnchorPosMs = std::max<std::int64_t>(0, currentPosMs);
    impl_->RebuildPlainSchedule();
    impl_->EvaluatePlainTimeline();
}

void AnimationEngine::NudgePlainAnchor(int deltaLines, std::int64_t currentPosMs) {
    if (impl_->document.lines.empty() || deltaLines == 0) {
        return;
    }
    const int nextLine = impl_->estimatedCurrentLine + deltaLines;
    ReAnchorPlainAtLine(nextLine, currentPosMs);
}

int AnimationEngine::GetCurrentPlainLineIndex() const noexcept {
    return impl_->estimatedCurrentLine;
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

    if (impl_->transitionProgress < 1.0f) {
        impl_->transitionProgress = std::min(1.0f, impl_->transitionProgress + dt / kTransitionDurationSec);
        if (impl_->transitionProgress >= 1.0f) {
            impl_->previousLineIndex = -1;
        }
    }

    if (impl_->springActive) {
        const bool isBounce = (impl_->settings.transitionMode == core::TransitionMode::SpringBounce);
        const float stiffness = isBounce ? kBounceStiffness : kSlideStiffness;
        const float damping = isBounce ? kBounceDamping : kSlideDamping;

        const float disp = impl_->scrollCurrent - impl_->scrollTarget;
        const float accel = -stiffness * disp - damping * impl_->scrollVelocity;
        impl_->scrollVelocity += accel * dt;
        impl_->scrollCurrent += impl_->scrollVelocity * dt;

        if (std::abs(impl_->scrollTarget - impl_->scrollCurrent) < kSpringSettlePosEps &&
            std::abs(impl_->scrollVelocity) < kSpringSettleVelEps) {
            impl_->scrollCurrent = impl_->scrollTarget;
            impl_->scrollVelocity = 0.0f;
            impl_->springActive = false;
        }
    }

    const bool animateIndicator =
        impl_->playbackStatus == core::PlaybackStatus::Playing &&
        (impl_->inInstrumentalGap || impl_->document.lines.empty());
    if (animateIndicator) {
        impl_->indicatorPhaseSec += dt;
        if (impl_->indicatorPhaseSec > 1000.0f) {
            impl_->indicatorPhaseSec = std::fmod(impl_->indicatorPhaseSec, 6.2831853f);
        }
    }
}

FrameAnimationState AnimationEngine::GetFrameState() const {
    FrameAnimationState state{};
    state.effectivePositionMs = impl_->EffectivePositionMs();
    state.activeLineIndex = impl_->activeLineIndex;
    state.previousLineIndex = impl_->previousLineIndex;
    state.transitionProgress = impl_->transitionProgress;
    state.scrollLinePosition = impl_->scrollCurrent;
    state.inInstrumentalGap = impl_->inInstrumentalGap;
    state.pulsePhase = impl_->indicatorPhaseSec;
    state.isEstimatedScroll =
        impl_->document.isEstimatedScroll ||
        (impl_->document.syncKind == core::LyricsSyncKind::Plain && !impl_->document.lines.empty());
    state.estimatedCurrentLineIndex = impl_->estimatedCurrentLine;
    state.estimatedLineFraction = impl_->estimatedLineFrac;
    state.estimatedScrollProgress = impl_->estimatedTotalProgress;
    state.isTransitioning = (impl_->transitionProgress < 1.0f) || impl_->springActive;

    for (std::size_t i = 0; i < 3; ++i) {
        const float wave = 0.5f + 0.5f * std::sin(impl_->indicatorPhaseSec * 2.6f - static_cast<float>(i) * 0.85f);
        state.breathingDots[i].alpha = 0.28f + 0.68f * wave;
        state.breathingDots[i].scale = 0.78f + 0.34f * wave;
    }

    for (std::size_t i = 0; i < 4; ++i) {
        const float freq = 4.2f + static_cast<float>(i) * 0.9f;
        const float wave = 0.5f + 0.5f * std::sin(impl_->indicatorPhaseSec * freq + static_cast<float>(i) * 1.15f);
        state.equalizerBars[i] = 0.28f + 0.72f * wave;
    }

    return state;
}

bool AnimationEngine::NeedsContinuousAnimation() const {
    if (impl_->transitionProgress < 1.0f || impl_->springActive) {
        return true;
    }
    if (impl_->playbackStatus != core::PlaybackStatus::Playing) {
        return false;
    }
    if (impl_->document.lines.empty()) {
        return impl_->settings.gapIndicatorStyle == core::GapIndicatorStyle::MusicIcon ||
               impl_->settings.gapIndicatorStyle == core::GapIndicatorStyle::BreathingDots ||
               impl_->settings.gapIndicatorStyle == core::GapIndicatorStyle::MinimalEqualizer;
    }
    if (impl_->inInstrumentalGap) {
        return impl_->settings.gapIndicatorStyle == core::GapIndicatorStyle::MusicIcon ||
               impl_->settings.gapIndicatorStyle == core::GapIndicatorStyle::BreathingDots ||
               impl_->settings.gapIndicatorStyle == core::GapIndicatorStyle::MinimalEqualizer;
    }
    if (impl_->document.isEstimatedScroll || impl_->document.syncKind == core::LyricsSyncKind::Plain) {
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
