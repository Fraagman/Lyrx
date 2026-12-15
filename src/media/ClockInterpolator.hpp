#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <mutex>

namespace lyrx::media {

class ClockInterpolator {
public:
    ClockInterpolator();

    void UpdateFromSmtc(
        std::int64_t reportedPositionMs,
        std::int64_t durationMs,
        core::PlaybackStatus status,
        double playbackRate,
        std::int64_t ageSinceLastUpdateMs = 0);

    void Reset();

    [[nodiscard]] std::int64_t GetCurrentPositionMs() const;
    [[nodiscard]] core::TimelineState GetState() const;

private:
    static std::int64_t QueryQpcTicks() noexcept;
    static std::int64_t QueryQpcFrequency() noexcept;

    mutable std::mutex mutex_;
    core::TimelineState state_{};
    std::int64_t qpcFrequency_ = 1;
};

} // namespace lyrx::media
