#include "media/SmtcMonitor.hpp"

#include "core/Logger.hpp"
#include "media/AccentExtractor.hpp"
#include "media/ClockInterpolator.hpp"
#include "media/MetadataSanitizer.hpp"
#include "media/SourceFilter.hpp"

#include <windows.h>

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace lyrx::media {

namespace {

using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSession;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionManager;
using winrt::Windows::Media::Control::GlobalSystemMediaTransportControlsSessionPlaybackStatus;
using winrt::Windows::Storage::Streams::Buffer;
using winrt::Windows::Storage::Streams::DataReader;
using winrt::Windows::Storage::Streams::InputStreamOptions;
using winrt::Windows::Storage::Streams::IRandomAccessStreamReference;

constexpr std::uint32_t kMaxThumbnailBytes = 8U * 1024U * 1024U;
constexpr std::uint32_t kFallbackThumbnailReadBytes = 2U * 1024U * 1024U;

core::PlaybackStatus MapPlaybackStatus(GlobalSystemMediaTransportControlsSessionPlaybackStatus status) noexcept {
    switch (status) {
    case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing:
        return core::PlaybackStatus::Playing;
    case GlobalSystemMediaTransportControlsSessionPlaybackStatus::Paused:
        return core::PlaybackStatus::Paused;
    default:
        return core::PlaybackStatus::Stopped;
    }
}

std::int64_t TimeSpanToMs(winrt::Windows::Foundation::TimeSpan ts) noexcept {
    return std::chrono::duration_cast<std::chrono::milliseconds>(ts).count();
}

} // namespace

struct SmtcMonitor::Impl : public std::enable_shared_from_this<SmtcMonitor::Impl> {
    explicit Impl(core::IAppDispatcher& disp)
        : dispatcher(disp) {}

    core::IAppDispatcher& dispatcher;
    std::atomic<core::IMediaObserver*> observer{nullptr};
    ClockInterpolator clock;
    SourceFilter filter;

    mutable std::mutex stateMutex;
    std::optional<core::MediaTrackInfo> currentTrack;
    std::atomic<std::uint64_t> trackGeneration{0};

    std::mutex workerMutex;
    std::condition_variable workerCv;
    std::deque<std::function<void()>> workerQueue;
    std::atomic<bool> running{false};
    std::thread workerThread;

    // Accessed strictly on workerThread.
    GlobalSystemMediaTransportControlsSessionManager sessionManager{nullptr};
    GlobalSystemMediaTransportControlsSession activeSession{nullptr};
    winrt::event_token currentSessionChangedToken{};
    winrt::event_token sessionsChangedToken{};
    winrt::event_token mediaPropsToken{};
    winrt::event_token playbackInfoToken{};
    winrt::event_token timelinePropsToken{};

    void EnqueueWorkerTask(std::function<void()> task) {
        {
            std::scoped_lock lock(workerMutex);
            if (!running.load(std::memory_order_relaxed)) {
                return;
            }
            workerQueue.push_back(std::move(task));
        }
        workerCv.notify_one();
    }

    void PostTrackChanged(const core::MediaTrackInfo& track) {
        auto weak = weak_from_this();
        dispatcher.PostUiTask([weak, track]() {
            auto self = weak.lock();
            if (!self || !self->running.load(std::memory_order_relaxed)) {
                return;
            }
            if (auto* obs = self->observer.load(std::memory_order_acquire)) {
                obs->OnTrackChanged(track);
            }
        });
    }

    void PostTimelineChanged(const core::TimelineState& state) {
        auto weak = weak_from_this();
        dispatcher.PostUiTask([weak, state]() {
            auto self = weak.lock();
            if (!self || !self->running.load(std::memory_order_relaxed)) {
                return;
            }
            if (auto* obs = self->observer.load(std::memory_order_acquire)) {
                obs->OnTimelineChanged(state);
            }
        });
    }

    void DetachActiveSession() {
        if (activeSession == nullptr) {
            return;
        }
        try {
            if (mediaPropsToken) {
                activeSession.MediaPropertiesChanged(mediaPropsToken);
                mediaPropsToken = {};
            }
            if (playbackInfoToken) {
                activeSession.PlaybackInfoChanged(playbackInfoToken);
                playbackInfoToken = {};
            }
            if (timelinePropsToken) {
                activeSession.TimelinePropertiesChanged(timelinePropsToken);
                timelinePropsToken = {};
            }
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Warn, "SMTC", "DetachActiveSession", ex.code());
        }
        activeSession = nullptr;
    }

    GlobalSystemMediaTransportControlsSession SelectPreferredSession() const {
        if (sessionManager == nullptr) {
            return nullptr;
        }

        try {
            const auto current = sessionManager.GetCurrentSession();
            const auto sessions = sessionManager.GetSessions();

            GlobalSystemMediaTransportControlsSession firstPlaying{nullptr};
            GlobalSystemMediaTransportControlsSession firstAllowed{nullptr};

            for (const auto& s : sessions) {
                if (s == nullptr) {
                    continue;
                }
                const std::string appId = winrt::to_string(s.SourceAppUserModelId());
                if (!filter.IsAllowed(appId)) {
                    continue;
                }
                if (firstAllowed == nullptr) {
                    firstAllowed = s;
                }
                const auto playback = s.GetPlaybackInfo();
                if (playback != nullptr &&
                    playback.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing) {
                    if (current != nullptr && s.SourceAppUserModelId() == current.SourceAppUserModelId()) {
                        return s;
                    }
                    if (firstPlaying == nullptr) {
                        firstPlaying = s;
                    }
                }
            }

            if (firstPlaying != nullptr) {
                return firstPlaying;
            }
            if (current != nullptr && filter.IsAllowed(winrt::to_string(current.SourceAppUserModelId()))) {
                return current;
            }
            return firstAllowed;
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Warn, "SMTC", "SelectPreferredSession", ex.code());
            return nullptr;
        }
    }

    void RefreshTimelineAndPlayback() {
        if (activeSession == nullptr) {
            clock.Reset();
            PostTimelineChanged(clock.GetState());
            return;
        }

        try {
            const auto playback = activeSession.GetPlaybackInfo();
            const auto timeline = activeSession.GetTimelineProperties();

            core::PlaybackStatus status = core::PlaybackStatus::Stopped;
            double rate = 1.0;
            if (playback != nullptr) {
                status = MapPlaybackStatus(playback.PlaybackStatus());
                if (auto r = playback.PlaybackRate()) {
                    rate = r.Value();
                }
            }

            std::int64_t posMs = 0;
            std::int64_t durationMs = 0;
            std::int64_t ageMs = 0;
            if (timeline != nullptr) {
                const auto startMs = TimeSpanToMs(timeline.StartTime());
                const auto endMs = TimeSpanToMs(timeline.EndTime());
                const auto rawPosMs = TimeSpanToMs(timeline.Position());
                durationMs = (endMs > startMs) ? (endMs - startMs) : 0;
                posMs = (rawPosMs >= startMs) ? (rawPosMs - startMs) : rawPosMs;

                const auto lastUpdated = timeline.LastUpdatedTime();
                const auto now = winrt::clock::now();
                if (now > lastUpdated) {
                    ageMs = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastUpdated).count();
                }
            }

            clock.UpdateFromSmtc(posMs, durationMs, status, rate, ageMs);
            if (durationMs > 0) {
                std::optional<core::MediaTrackInfo> updatedTrack;
                {
                    std::scoped_lock lock(stateMutex);
                    if (currentTrack.has_value() && currentTrack->durationMs <= 0) {
                        currentTrack->durationMs = durationMs;
                        updatedTrack = currentTrack;
                    }
                }
                if (updatedTrack.has_value()) {
                    PostTrackChanged(*updatedTrack);
                }
            }
            PostTimelineChanged(clock.GetState());
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Warn, "SMTC", "RefreshTimelineAndPlayback", ex.code());
        }
    }

    void StartThumbnailExtraction(const IRandomAccessStreamReference& thumbRef, std::uint64_t gen) {
        if (thumbRef == nullptr) {
            return;
        }

        try {
            auto openOp = thumbRef.OpenReadAsync();
            auto weak = weak_from_this();
            openOp.Completed([weak, gen](const auto& op, winrt::Windows::Foundation::AsyncStatus status) {
                auto self = weak.lock();
                if (!self || !self->running.load(std::memory_order_relaxed)) {
                    return;
                }
                if (self->trackGeneration.load(std::memory_order_acquire) != gen) {
                    return;
                }
                if (status != winrt::Windows::Foundation::AsyncStatus::Completed) {
                    return;
                }

                try {
                    const auto stream = op.GetResults();
                    if (stream == nullptr) {
                        return;
                    }
                    const std::uint64_t rawSize = stream.Size();
                    const std::uint32_t readSize = (rawSize > 0)
                        ? static_cast<std::uint32_t>(std::min<std::uint64_t>(rawSize, kMaxThumbnailBytes))
                        : kFallbackThumbnailReadBytes;

                    Buffer buffer(readSize);
                    auto readOp = stream.ReadAsync(buffer, readSize, InputStreamOptions::None);
                    readOp.Completed([weak, gen, stream](const auto& rOp, winrt::Windows::Foundation::AsyncStatus rStatus) {
                        auto innerSelf = weak.lock();
                        if (!innerSelf || !innerSelf->running.load(std::memory_order_relaxed)) {
                            return;
                        }
                        if (innerSelf->trackGeneration.load(std::memory_order_acquire) != gen) {
                            return;
                        }
                        if (rStatus != winrt::Windows::Foundation::AsyncStatus::Completed) {
                            return;
                        }

                        try {
                            const auto resultBuf = rOp.GetResults();
                            if (resultBuf == nullptr || resultBuf.Length() == 0) {
                                return;
                            }
                            std::vector<std::uint8_t> bytes(resultBuf.Length());
                            auto reader = DataReader::FromBuffer(resultBuf);
                            reader.ReadBytes(bytes);

                            innerSelf->EnqueueWorkerTask([weak, gen, bytes = std::move(bytes)]() {
                                auto workerSelf = weak.lock();
                                if (!workerSelf || !workerSelf->running.load(std::memory_order_relaxed)) {
                                    return;
                                }
                                if (workerSelf->trackGeneration.load(std::memory_order_acquire) != gen) {
                                    return;
                                }

                                auto extracted = AccentExtractor::ExtractFromEncodedBytes(bytes.data(), bytes.size(), 128);
                                if (!extracted.ok()) {
                                    LYRX_LOG_DEBUG("SMTC", "Thumbnail decode failed: {}", extracted.error().message);
                                    return;
                                }

                                std::optional<core::MediaTrackInfo> updated;
                                {
                                    std::scoped_lock lock(workerSelf->stateMutex);
                                    if (workerSelf->trackGeneration.load(std::memory_order_acquire) != gen ||
                                        !workerSelf->currentTrack.has_value()) {
                                        return;
                                    }
                                    workerSelf->currentTrack->thumbnail = std::move(extracted.value().thumbnail);
                                    workerSelf->currentTrack->hasAccentColor = extracted.value().hasAccentColor;
                                    workerSelf->currentTrack->accentColor = extracted.value().accentColor;
                                    updated = workerSelf->currentTrack;
                                }

                                if (updated.has_value()) {
                                    workerSelf->PostTrackChanged(*updated);
                                }
                            });
                        } catch (const winrt::hresult_error& ex) {
                            core::Logger::LogHr(core::LogLevel::Debug, "SMTC", "Thumbnail ReadAsync", ex.code());
                        }
                    });
                } catch (const winrt::hresult_error& ex) {
                    core::Logger::LogHr(core::LogLevel::Debug, "SMTC", "Thumbnail OpenReadAsync.GetResults", ex.code());
                }
            });
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Debug, "SMTC", "Thumbnail OpenReadAsync", ex.code());
        }
    }

    void RefreshMediaProperties() {
        if (activeSession == nullptr) {
            trackGeneration.fetch_add(1, std::memory_order_acq_rel);
            {
                std::scoped_lock lock(stateMutex);
                currentTrack.reset();
            }
            PostTrackChanged(core::MediaTrackInfo{});
            return;
        }

        try {
            const std::string appId = winrt::to_string(activeSession.SourceAppUserModelId());
            const auto timeline = activeSession.GetTimelineProperties();
            std::int64_t durationMs = 0;
            if (timeline != nullptr) {
                const auto startMs = TimeSpanToMs(timeline.StartTime());
                const auto endMs = TimeSpanToMs(timeline.EndTime());
                durationMs = (endMs > startMs) ? (endMs - startMs) : 0;
            }

            const auto asyncOp = activeSession.TryGetMediaPropertiesAsync();
            auto weak = weak_from_this();
            asyncOp.Completed([weak, appId, durationMs](const auto& op, winrt::Windows::Foundation::AsyncStatus status) {
                auto self = weak.lock();
                if (!self || !self->running.load(std::memory_order_relaxed)) {
                    return;
                }
                if (status != winrt::Windows::Foundation::AsyncStatus::Completed) {
                    return;
                }
                try {
                    const auto props = op.GetResults();
                    if (props == nullptr) {
                        return;
                    }
                    const std::string rawTitle = winrt::to_string(props.Title());
                    const std::string rawArtist = winrt::to_string(props.Artist());
                    const std::string album = winrt::to_string(props.AlbumTitle());
                    const auto sanitized = MetadataSanitizer::Sanitize(rawTitle, rawArtist);

                    core::MediaTrackInfo info;
                    info.trackKey = sanitized.trackKey;
                    info.title = sanitized.title;
                    info.artist = sanitized.artist;
                    info.album = album;
                    info.rawTitle = rawTitle;
                    info.rawArtist = rawArtist;
                    info.sourceAppId = appId;
                    info.durationMs = durationMs;

                    const std::uint64_t gen = self->trackGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
                    {
                        std::scoped_lock lock(self->stateMutex);
                        self->currentTrack = info;
                    }

                    LYRX_LOG_INFO("SMTC", "Track: \"{}\" - \"{}\" (app={}, duration={}ms)",
                                  info.artist, info.title, info.sourceAppId, info.durationMs);

                    self->PostTrackChanged(info);
                    self->StartThumbnailExtraction(props.Thumbnail(), gen);
                } catch (const winrt::hresult_error& ex) {
                    core::Logger::LogHr(core::LogLevel::Warn, "SMTC", "TryGetMediaPropertiesAsync.GetResults", ex.code());
                }
            });
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Warn, "SMTC", "RefreshMediaProperties", ex.code());
        }
    }

    void RebindPreferredSession() {
        auto preferred = SelectPreferredSession();

        const bool sameSession = (activeSession != nullptr && preferred != nullptr &&
                                  activeSession.SourceAppUserModelId() == preferred.SourceAppUserModelId());
        if (sameSession) {
            RefreshTimelineAndPlayback();
            return;
        }

        DetachActiveSession();
        activeSession = preferred;

        if (activeSession == nullptr) {
            LYRX_LOG_INFO("SMTC", "No active allowed SMTC session");
            RefreshMediaProperties();
            RefreshTimelineAndPlayback();
            return;
        }

        try {
            const std::string appId = winrt::to_string(activeSession.SourceAppUserModelId());
            LYRX_LOG_INFO("SMTC", "Bound SMTC session: {}", appId);

            auto weak = weak_from_this();
            mediaPropsToken = activeSession.MediaPropertiesChanged([weak](const auto&, const auto&) {
                if (auto self = weak.lock()) {
                    self->EnqueueWorkerTask([weak]() {
                        if (auto s = weak.lock()) {
                            s->RefreshMediaProperties();
                        }
                    });
                }
            });
            playbackInfoToken = activeSession.PlaybackInfoChanged([weak](const auto&, const auto&) {
                if (auto self = weak.lock()) {
                    self->EnqueueWorkerTask([weak]() {
                        if (auto s = weak.lock()) {
                            s->RefreshTimelineAndPlayback();
                            s->RebindPreferredSession();
                        }
                    });
                }
            });
            timelinePropsToken = activeSession.TimelinePropertiesChanged([weak](const auto&, const auto&) {
                if (auto self = weak.lock()) {
                    self->EnqueueWorkerTask([weak]() {
                        if (auto s = weak.lock()) {
                            s->RefreshTimelineAndPlayback();
                        }
                    });
                }
            });

            RefreshMediaProperties();
            RefreshTimelineAndPlayback();
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Error, "SMTC", "AttachActiveSession", ex.code());
            DetachActiveSession();
        }
    }

    void WorkerMain() {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        LYRX_LOG_INFO("SMTC", "SMTC worker thread initialized (MTA)");

        try {
            const auto asyncMgr = GlobalSystemMediaTransportControlsSessionManager::RequestAsync();
            auto weak = weak_from_this();
            asyncMgr.Completed([weak](const auto& op, winrt::Windows::Foundation::AsyncStatus status) {
                auto self = weak.lock();
                if (!self || !self->running.load(std::memory_order_relaxed)) {
                    return;
                }
                if (status != winrt::Windows::Foundation::AsyncStatus::Completed) {
                    LYRX_LOG_ERROR("SMTC", "SessionManager::RequestAsync did not complete");
                    return;
                }
                try {
                    auto mgr = op.GetResults();
                    self->EnqueueWorkerTask([weak, mgr = std::move(mgr)]() {
                        auto s = weak.lock();
                        if (!s || !s->running.load(std::memory_order_relaxed)) {
                            return;
                        }
                        s->sessionManager = mgr;
                        if (s->sessionManager == nullptr) {
                            return;
                        }
                        s->currentSessionChangedToken = s->sessionManager.CurrentSessionChanged([weak](const auto&, const auto&) {
                            if (auto inner = weak.lock()) {
                                inner->EnqueueWorkerTask([weak]() {
                                    if (auto x = weak.lock()) {
                                        x->RebindPreferredSession();
                                    }
                                });
                            }
                        });
                        s->sessionsChangedToken = s->sessionManager.SessionsChanged([weak](const auto&, const auto&) {
                            if (auto inner = weak.lock()) {
                                inner->EnqueueWorkerTask([weak]() {
                                    if (auto x = weak.lock()) {
                                        x->RebindPreferredSession();
                                    }
                                });
                            }
                        });
                        s->RebindPreferredSession();
                    });
                } catch (const winrt::hresult_error& ex) {
                    core::Logger::LogHr(core::LogLevel::Error, "SMTC", "SessionManager::RequestAsync.GetResults", ex.code());
                }
            });
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Error, "SMTC", "RequestAsync", ex.code());
        }

        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock lock(workerMutex);
                workerCv.wait(lock, [this]() {
                    return !running.load(std::memory_order_relaxed) || !workerQueue.empty();
                });
                if (!running.load(std::memory_order_relaxed) && workerQueue.empty()) {
                    break;
                }
                task = std::move(workerQueue.front());
                workerQueue.pop_front();
            }
            if (task) {
                task();
            }
        }

        DetachActiveSession();
        if (sessionManager != nullptr) {
            try {
                if (currentSessionChangedToken) {
                    sessionManager.CurrentSessionChanged(currentSessionChangedToken);
                }
                if (sessionsChangedToken) {
                    sessionManager.SessionsChanged(sessionsChangedToken);
                }
            } catch (...) {
            }
            sessionManager = nullptr;
        }

        winrt::uninit_apartment();
        LYRX_LOG_INFO("SMTC", "SMTC worker thread stopped");
    }
};

SmtcMonitor::SmtcMonitor(core::IAppDispatcher& dispatcher)
    : impl_(std::make_shared<Impl>(dispatcher)) {}

SmtcMonitor::~SmtcMonitor() {
    Stop();
}

core::Result<void> SmtcMonitor::Start(core::IMediaObserver* observer) {
    if (impl_->running.load(std::memory_order_relaxed)) {
        return core::Result<void>::Ok();
    }

    impl_->observer.store(observer, std::memory_order_release);
    impl_->running.store(true, std::memory_order_relaxed);
    impl_->workerThread = std::thread([impl = impl_]() { impl->WorkerMain(); });
    return core::Result<void>::Ok();
}

void SmtcMonitor::Stop() {
    impl_->observer.store(nullptr, std::memory_order_release);
    if (!impl_->running.exchange(false, std::memory_order_relaxed)) {
        return;
    }
    impl_->workerCv.notify_all();
    if (impl_->workerThread.joinable()) {
        impl_->workerThread.join();
    }
}

void SmtcMonitor::SetSourceFilter(core::SourceFilterMode mode, std::vector<std::string> appIds) {
    impl_->filter.Configure(mode, std::move(appIds));
    auto weak = impl_->weak_from_this();
    impl_->EnqueueWorkerTask([weak]() {
        if (auto self = weak.lock()) {
            self->RebindPreferredSession();
        }
    });
}

void SmtcMonitor::SendTransportCommand(core::TransportCommand command) {
    auto weak = impl_->weak_from_this();
    impl_->EnqueueWorkerTask([weak, command]() {
        auto self = weak.lock();
        if (!self || self->activeSession == nullptr) {
            return;
        }
        try {
            switch (command) {
            case core::TransportCommand::PlayPause:
                self->activeSession.TryTogglePlayPauseAsync();
                break;
            case core::TransportCommand::Next:
                self->activeSession.TrySkipNextAsync();
                break;
            case core::TransportCommand::Previous:
                self->activeSession.TrySkipPreviousAsync();
                break;
            }
        } catch (const winrt::hresult_error& ex) {
            core::Logger::LogHr(core::LogLevel::Warn, "SMTC", "SendTransportCommand", ex.code());
        }
    });
}

std::int64_t SmtcMonitor::GetInterpolatedPositionMs() const {
    return impl_->clock.GetCurrentPositionMs();
}

core::TimelineState SmtcMonitor::GetTimelineState() const {
    return impl_->clock.GetState();
}

std::optional<core::MediaTrackInfo> SmtcMonitor::GetCurrentTrack() const {
    std::scoped_lock lock(impl_->stateMutex);
    return impl_->currentTrack;
}

} // namespace lyrx::media
