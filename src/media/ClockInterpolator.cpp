#include "media/ClockInterpolator.hpp"

#include <windows.h>

#include <algorithm>
#include <cmath>

namespace lyrx::media {

namespace {

constexpr std::int64_t kDriftResyncThresholdMs = 150;

} // namespace

ClockInterpolator::ClockInterpolator()
    : qpcFrequency_(QueryQpcFrequency()) {
    state_.qpcFrequency = qpcFrequency_;
}

std::int64_t ClockInterpolator::QueryQpcTicks() noexcept {
    LARGE_INTEGER li{};
    QueryPerformanceCounter(&li);
    return li.QuadPart;
}

std::int64_t ClockInterpolator::QueryQpcFrequency() noexcept {
    LARGE_INTEGER li{};
    if (QueryPerformanceFrequency(&li) && li.QuadPart > 0) {
        return li.QuadPart;
    }
    return 10000000;
}

void ClockInterpolator::UpdateFromSmtc(
    std::int64_t reportedPositionMs,
    std::int64_t durationMs,
    core::PlaybackStatus status,
    double playbackRate,
    std::int64_t ageSinceLastUpdateMs) {
    const std::int64_t nowTicks = QueryQpcTicks();
    const double safeRate = (playbackRate > 0.05 && playbackRate <= 4.0) ? playbackRate : 1.0;

    std::int64_t adjustedPosMs = reportedPositionMs;
    if (status == core::PlaybackStatus::Playing && ageSinceLastUpdateMs > 0 && ageSinceLastUpdateMs < 30000) {
        adjustedPosMs += static_cast<std::int64_t>(std::llround(static_cast<double>(ageSinceLastUpdateMs) * safeRate));
    }
    if (durationMs > 0) {
        adjustedPosMs = std::clamp<std::int64_t>(adjustedPosMs, 0, durationMs);
    } else {
        adjustedPosMs = std::max<std::int64_t>(0, adjustedPosMs);
    }

    std::scoped_lock lock(mutex_);

    if (state_.status == core::PlaybackStatus::Playing && status == core::PlaybackStatus::Playing &&
        state_.anchorQpcTicks > 0) {
        const double elapsedSec = static_cast<double>(nowTicks - state_.anchorQpcTicks) /
                                  static_cast<double>(qpcFrequency_);
        const std::int64_t estimatedMs = state_.positionMs +
            static_cast<std::int64_t>(std::llround(elapsedSec * 1000.0 * state_.playbackRate));
        const std::int64_t drift = std::abs(adjustedPosMs - estimatedMs);

        if (drift <= kDriftResyncThresholdMs && durationMs == state_.durationMs) {
            // Keep smooth monotonic anchor unless drift exceeds 150 ms.
            return;
        }
    }

    state_.positionMs = adjustedPosMs;
    state_.durationMs = std::max<std::int64_t>(0, durationMs);
    state_.status = status;
    state_.playbackRate = safeRate;
    state_.anchorQpcTicks = nowTicks;
    state_.qpcFrequency = qpcFrequency_;
}

void ClockInterpolator::Reset() {
    std::scoped_lock lock(mutex_);
    state_ = core::TimelineState{};
    state_.qpcFrequency = qpcFrequency_;
}

std::int64_t ClockInterpolator::GetCurrentPositionMs() const {
    std::scoped_lock lock(mutex_);
    if (state_.status != core::PlaybackStatus::Playing || state_.anchorQpcTicks <= 0) {
        return state_.positionMs;
    }

    const std::int64_t nowTicks = QueryQpcTicks();
    const double elapsedSec = static_cast<double>(nowTicks - state_.anchorQpcTicks) /
                              static_cast<double>(qpcFrequency_);
    std::int64_t pos = state_.positionMs +
        static_cast<std::int64_t>(std::llround(elapsedSec * 1000.0 * state_.playbackRate));

    if (state_.durationMs > 0) {
        pos = std::clamp<std::int64_t>(pos, 0, state_.durationMs);
    } else {
        pos = std::max<std::int64_t>(0, pos);
    }
    return pos;
}

core::TimelineState ClockInterpolator::GetState() const {
    std::scoped_lock lock(mutex_);
    core::TimelineState copy = state_;
    if (copy.status == core::PlaybackStatus::Playing && copy.anchorQpcTicks > 0) {
        const std::int64_t nowTicks = QueryQpcTicks();
        const double elapsedSec = static_cast<double>(nowTicks - copy.anchorQpcTicks) /
                                  static_cast<double>(qpcFrequency_);
        copy.positionMs += static_cast<std::int64_t>(std::llround(elapsedSec * 1000.0 * copy.playbackRate));
        if (copy.durationMs > 0) {
            copy.positionMs = std::clamp<std::int64_t>(copy.positionMs, 0, copy.durationMs);
        } else {
            copy.positionMs = std::max<std::int64_t>(0, copy.positionMs);
        }
        copy.anchorQpcTicks = nowTicks;
    }
    return copy;
}

} // namespace lyrx::media
