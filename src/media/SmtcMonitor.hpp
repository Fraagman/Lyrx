#pragma once

#include "core/Interfaces.hpp"

#include <memory>

namespace lyrx::media {

class SmtcMonitor final : public core::IMediaMonitor {
public:
    explicit SmtcMonitor(core::IAppDispatcher& dispatcher);
    ~SmtcMonitor() override;

    SmtcMonitor(const SmtcMonitor&) = delete;
    SmtcMonitor& operator=(const SmtcMonitor&) = delete;

    core::Result<void> Start(core::IMediaObserver* observer) override;
    void Stop() override;
    void SetSourceFilter(core::SourceFilterMode mode, std::vector<std::string> appIds) override;
    void SendTransportCommand(core::TransportCommand command) override;

    [[nodiscard]] std::int64_t GetInterpolatedPositionMs() const override;
    [[nodiscard]] core::TimelineState GetTimelineState() const override;
    [[nodiscard]] std::optional<core::MediaTrackInfo> GetCurrentTrack() const override;

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace lyrx::media
