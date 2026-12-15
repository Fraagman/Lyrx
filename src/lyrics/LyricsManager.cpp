#include "lyrics/LyricsManager.hpp"

#include "core/Logger.hpp"
#include "lyrics/LocalCache.hpp"
#include "lyrics/LocalLyricsLoader.hpp"
#include "lyrics/LrclibClient.hpp"
#include "lyrics/LyricsParser.hpp"
#include "lyrics/ScriptScorer.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace lyrx::lyrics {

namespace {

std::string SyncKindShortLabel(core::LyricsSyncKind kind) {
    switch (kind) {
    case core::LyricsSyncKind::WordSynced: return "Word";
    case core::LyricsSyncKind::LineSynced: return "Line";
    case core::LyricsSyncKind::Plain:      return "Plain";
    default:                               return "None";
    }
}

struct SessionCandidate {
    core::LyricsCandidateInfo info;
    core::LyricsDocument document;
};

struct SessionTrackData {
    core::MediaTrackInfo track;
    std::vector<SessionCandidate> candidates;
    std::size_t activeIndex = 0;
    std::int32_t offsetMs = 0;
    bool fromLocal = false;

    [[nodiscard]] core::LyricsDocument BuildActiveDocument() const {
        if (candidates.empty() || activeIndex >= candidates.size()) {
            core::LyricsDocument empty;
            empty.trackKey = track.trackKey;
            empty.offsetMs = offsetMs;
            return empty;
        }

        core::LyricsDocument doc = candidates[activeIndex].document;
        doc.trackKey = track.trackKey;
        doc.offsetMs = offsetMs;
        doc.activeCandidateId = candidates[activeIndex].info.id;
        doc.alternates.clear();
        doc.alternates.reserve(candidates.size());
        for (const auto& c : candidates) {
            doc.alternates.push_back(c.info);
        }
        return doc;
    }
};

} // namespace

struct LyricsManager::Impl : public std::enable_shared_from_this<LyricsManager::Impl> {
    Impl(core::IAppDispatcher& disp, std::filesystem::path localDir, std::filesystem::path cacheDir)
        : dispatcher(disp),
          localLoader(std::move(localDir)),
          localCache(std::move(cacheDir)) {}

    core::IAppDispatcher& dispatcher;
    LocalLyricsLoader localLoader;
    LocalCache localCache;
    LrclibClient lrclibClient;

    std::atomic<core::ILyricsObserver*> observer{nullptr};
    std::atomic<bool> running{false};
    std::atomic<std::uint64_t> latestRequestSeq{0};

    std::mutex cancelMutex;
    std::shared_ptr<std::atomic<bool>> currentCancelFlag;

    std::mutex activeTrackMutex;
    std::string activeRequestTrackKey;
    bool activePreferOriginalScript = true;

    std::mutex sessionMutex;
    std::unordered_map<std::string, SessionTrackData> sessionsByTrackKey;

    std::mutex workerMutex;
    std::condition_variable workerCv;
    std::deque<std::function<void()>> workerQueue;
    std::thread workerThread;

    void EnqueueTask(std::function<void()> task) {
        {
            std::scoped_lock lock(workerMutex);
            if (!running.load(std::memory_order_relaxed)) {
                return;
            }
            workerQueue.push_back(std::move(task));
        }
        workerCv.notify_one();
    }

    void PostLyricsReady(core::LyricsDocument doc) {
        auto weak = weak_from_this();
        dispatcher.PostUiTask([weak, doc = std::move(doc)]() {
            auto self = weak.lock();
            if (!self || !self->running.load(std::memory_order_relaxed)) {
                return;
            }
            if (auto* obs = self->observer.load(std::memory_order_acquire)) {
                obs->OnLyricsReady(doc);
            }
        });
    }

    void PostStatusChanged(std::string trackKey, bool loading, std::string statusTag) {
        auto weak = weak_from_this();
        dispatcher.PostUiTask([weak, trackKey = std::move(trackKey), loading, statusTag = std::move(statusTag)]() {
            auto self = weak.lock();
            if (!self || !self->running.load(std::memory_order_relaxed)) {
                return;
            }
            if (auto* obs = self->observer.load(std::memory_order_acquire)) {
                obs->OnLyricsStatusChanged(trackKey, loading, statusTag);
            }
        });
    }

    bool IsCancelled(std::uint64_t seq, const std::shared_ptr<std::atomic<bool>>& cancelFlag) const noexcept {
        return !running.load(std::memory_order_relaxed) ||
               cancelFlag->load(std::memory_order_acquire) ||
               latestRequestSeq.load(std::memory_order_acquire) != seq;
    }

    void ProcessLyricsRequest(
        std::uint64_t seq,
        std::shared_ptr<std::atomic<bool>> cancelFlag,
        core::MediaTrackInfo track,
        bool preferOriginalScript) {
        if (IsCancelled(seq, cancelFlag)) {
            return;
        }

        if (track.trackKey.empty() || track.title.empty()) {
            core::LyricsDocument empty;
            empty.trackKey = track.trackKey;
            PostStatusChanged(track.trackKey, false, "");
            PostLyricsReady(std::move(empty));
            return;
        }

        PostStatusChanged(track.trackKey, true, "Searching...");

        // Read existing cache entry once to recover any persisted offset/candidate choice.
        const auto existingCache = localCache.Load(track.artist, track.title, track.durationMs);
        const std::int32_t persistedOffset = existingCache.ok() ? existingCache.value().offsetMs : 0;
        const std::string persistedCandidateId = existingCache.ok() ? existingCache.value().activeCandidateId : std::string{};

        // 1. Local lyrics folder override.
        if (auto localRes = localLoader.LoadForTrack(track); localRes.ok() && !localRes.value().candidates.empty()) {
            if (IsCancelled(seq, cancelFlag)) {
                return;
            }

            SessionTrackData session;
            session.track = track;
            session.offsetMs = persistedOffset;
            session.fromLocal = true;

            for (auto& lc : localRes.value().candidates) {
                session.candidates.push_back(SessionCandidate{
                    std::move(lc.info),
                    std::move(lc.document)
                });
            }

            if (!persistedCandidateId.empty()) {
                for (std::size_t i = 0; i < session.candidates.size(); ++i) {
                    if (session.candidates[i].info.id == persistedCandidateId) {
                        session.activeIndex = i;
                        break;
                    }
                }
            }

            core::LyricsDocument doc = session.BuildActiveDocument();
            {
                std::scoped_lock lock(sessionMutex);
                sessionsByTrackKey[track.trackKey] = std::move(session);
            }

            LYRX_LOG_INFO("Lyrics", "Loaded local lyrics for '{}' ({} candidate(s))",
                          track.trackKey, doc.alternates.size());
            PostStatusChanged(track.trackKey, false, doc.isEstimatedScroll ? "Local (Estimated)" : "Local");
            PostLyricsReady(std::move(doc));
            return;
        }

        if (IsCancelled(seq, cancelFlag)) {
            return;
        }

        // 2. Persistent local JSON cache.
        if (existingCache.ok() && !existingCache.value().candidates.empty()) {
            const auto& cached = existingCache.value();
            SessionTrackData session;
            session.track = track;
            session.offsetMs = cached.offsetMs;
            session.fromLocal = false;

            std::vector<CandidateScoreInput> scoreInputs;
            scoreInputs.reserve(cached.candidates.size());
            for (const auto& cc : cached.candidates) {
                session.candidates.push_back(SessionCandidate{cc.info, cc.document});
                scoreInputs.push_back(CandidateScoreInput{
                    cc.info.id,
                    cc.info.syncKind,
                    cc.info.script,
                    cc.info.durationMs,
                    false,
                    false
                });
            }

            std::size_t chosenIdx = 0;
            bool matchedPersisted = false;
            if (!cached.activeCandidateId.empty()) {
                for (std::size_t i = 0; i < session.candidates.size(); ++i) {
                    if (session.candidates[i].info.id == cached.activeCandidateId) {
                        chosenIdx = i;
                        matchedPersisted = true;
                        break;
                    }
                }
            }
            if (!matchedPersisted && !scoreInputs.empty()) {
                const auto ranked = ScriptScorer::RankCandidates(scoreInputs, track.durationMs, preferOriginalScript);
                if (!ranked.empty()) {
                    chosenIdx = ranked.front();
                }
            }
            session.activeIndex = chosenIdx;

            core::LyricsDocument doc = session.BuildActiveDocument();
            {
                std::scoped_lock lock(sessionMutex);
                sessionsByTrackKey[track.trackKey] = std::move(session);
            }

            LYRX_LOG_INFO("Lyrics", "Loaded cached lyrics for '{}' (candidate={}, offset={}ms)",
                          track.trackKey, doc.activeCandidateId, doc.offsetMs);
            PostStatusChanged(track.trackKey, false, doc.isEstimatedScroll ? "Estimated scroll" : "Cached");
            PostLyricsReady(std::move(doc));
            return;
        }

        if (IsCancelled(seq, cancelFlag)) {
            return;
        }

        // 3. LRCLIB online fetch (/api/get + /api/search for native script & alternate candidates).
        std::vector<LrclibRecord> rawRecords;
        auto exactRes = lrclibClient.GetExact(track, *cancelFlag);
        if (IsCancelled(seq, cancelFlag)) {
            return;
        }
        if (exactRes.ok()) {
            rawRecords.push_back(std::move(exactRes.value()));
        }

        auto searchRes = lrclibClient.Search(track, *cancelFlag);
        if (IsCancelled(seq, cancelFlag)) {
            return;
        }
        if (searchRes.ok()) {
            for (auto& rec : searchRes.value()) {
                const bool duplicate = std::any_of(rawRecords.begin(), rawRecords.end(), [&](const LrclibRecord& existing) {
                    return existing.id != 0 && existing.id == rec.id;
                });
                if (!duplicate) {
                    rawRecords.push_back(std::move(rec));
                }
            }
        }

        std::vector<SessionCandidate> parsedCandidates;
        std::vector<CandidateScoreInput> scoreInputs;

        for (const auto& rec : rawRecords) {
            if (IsCancelled(seq, cancelFlag)) {
                return;
            }
            const std::int64_t parseDuration = (rec.durationMs > 0) ? rec.durationMs : track.durationMs;
            auto docRes = LyricsParser::ParseBest(
                rec.lyricsfileYaml, rec.syncedLyrics, rec.plainLyrics, parseDuration);
            if (!docRes.ok()) {
                continue;
            }

            core::LyricsDocument doc = std::move(docRes.value());
            doc.trackKey = track.trackKey;
            const core::ScriptType script = ScriptScorer::DetectDocumentScript(doc);

            core::LyricsCandidateInfo info;
            info.id = "lrclib:" + std::to_string(rec.id);
            info.label = ScriptScorer::ScriptDisplayName(script) + " - " + SyncKindShortLabel(doc.syncKind);
            info.source = "LRCLIB";
            info.syncKind = doc.syncKind;
            info.script = script;
            info.durationMs = rec.durationMs;
            doc.activeCandidateId = info.id;

            scoreInputs.push_back(CandidateScoreInput{
                info.id,
                info.syncKind,
                info.script,
                info.durationMs,
                rec.fromExactGet,
                rec.instrumental
            });
            parsedCandidates.push_back(SessionCandidate{std::move(info), std::move(doc)});
        }

        if (IsCancelled(seq, cancelFlag)) {
            return;
        }

        if (parsedCandidates.empty()) {
            LYRX_LOG_INFO("Lyrics", "No lyrics found on LRCLIB for '{}'", track.trackKey);
            core::LyricsDocument empty;
            empty.trackKey = track.trackKey;
            empty.offsetMs = persistedOffset;
            PostStatusChanged(track.trackKey, false, "No lyrics found");
            PostLyricsReady(std::move(empty));
            return;
        }

        const auto rankedIndices = ScriptScorer::RankCandidates(
            scoreInputs, track.durationMs, preferOriginalScript);

        SessionTrackData session;
        session.track = track;
        session.offsetMs = persistedOffset;
        session.fromLocal = false;
        session.candidates.reserve(rankedIndices.size());
        for (std::size_t idx : rankedIndices) {
            session.candidates.push_back(std::move(parsedCandidates[idx]));
        }
        session.activeIndex = 0;

        if (!persistedCandidateId.empty()) {
            for (std::size_t i = 0; i < session.candidates.size(); ++i) {
                if (session.candidates[i].info.id == persistedCandidateId) {
                    session.activeIndex = i;
                    break;
                }
            }
        }

        // Persist to LocalCache.
        CachedLyricsEntry cacheEntry;
        cacheEntry.cacheKey = LocalCache::BuildCacheKey(track.artist, track.title, track.durationMs);
        cacheEntry.trackKey = track.trackKey;
        cacheEntry.artist = track.artist;
        cacheEntry.title = track.title;
        cacheEntry.durationBucket = LocalCache::ComputeDurationBucket(track.durationMs);
        cacheEntry.offsetMs = session.offsetMs;
        cacheEntry.activeCandidateId = session.candidates[session.activeIndex].info.id;
        cacheEntry.candidates.reserve(session.candidates.size());
        for (const auto& sc : session.candidates) {
            cacheEntry.candidates.push_back(CachedCandidate{sc.info, sc.document});
        }
        localCache.Save(cacheEntry);

        core::LyricsDocument doc = session.BuildActiveDocument();
        {
            std::scoped_lock lock(sessionMutex);
            sessionsByTrackKey[track.trackKey] = std::move(session);
        }

        LYRX_LOG_INFO("Lyrics", "Fetched {} LRCLIB candidate(s) for '{}'; selected={} ({})",
                      doc.alternates.size(), track.trackKey, doc.activeCandidateId,
                      SyncKindShortLabel(doc.syncKind));
        PostStatusChanged(track.trackKey, false, doc.isEstimatedScroll ? "Estimated scroll" : "LRCLIB");
        PostLyricsReady(std::move(doc));
    }

    void WorkerMain() {
        LYRX_LOG_INFO("Lyrics", "Lyrics worker thread started");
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
        LYRX_LOG_INFO("Lyrics", "Lyrics worker thread stopped");
    }
};

LyricsManager::LyricsManager(
    core::IAppDispatcher& dispatcher,
    std::filesystem::path localDir,
    std::filesystem::path cacheDir)
    : impl_(std::make_shared<Impl>(dispatcher, std::move(localDir), std::move(cacheDir))) {}

LyricsManager::~LyricsManager() {
    Stop();
}

core::Result<void> LyricsManager::Start(core::ILyricsObserver* observer) {
    if (impl_->running.load(std::memory_order_relaxed)) {
        impl_->observer.store(observer, std::memory_order_release);
        return core::Result<void>::Ok();
    }

    impl_->observer.store(observer, std::memory_order_release);
    impl_->running.store(true, std::memory_order_relaxed);
    impl_->workerThread = std::thread([impl = impl_]() { impl->WorkerMain(); });
    return core::Result<void>::Ok();
}

void LyricsManager::Stop() {
    impl_->observer.store(nullptr, std::memory_order_release);
    {
        std::scoped_lock lock(impl_->cancelMutex);
        if (impl_->currentCancelFlag) {
            impl_->currentCancelFlag->store(true, std::memory_order_release);
        }
    }
    impl_->lrclibClient.CancelActiveRequests();

    if (!impl_->running.exchange(false, std::memory_order_relaxed)) {
        return;
    }

    impl_->workerCv.notify_all();
    if (impl_->workerThread.joinable()) {
        impl_->workerThread.join();
    }
}

void LyricsManager::RequestLyricsAsync(const core::MediaTrackInfo& track, bool preferOriginalScript) {
    {
        std::scoped_lock lock(impl_->activeTrackMutex);
        if (!track.trackKey.empty() &&
            track.trackKey == impl_->activeRequestTrackKey &&
            preferOriginalScript == impl_->activePreferOriginalScript) {
            // Avoid restarting the pipeline when SMTC fires a second OnTrackChanged with decoded album art.
            return;
        }
        impl_->activeRequestTrackKey = track.trackKey;
        impl_->activePreferOriginalScript = preferOriginalScript;
    }

    const std::uint64_t seq = impl_->latestRequestSeq.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto newFlag = std::make_shared<std::atomic<bool>>(false);
    {
        std::scoped_lock lock(impl_->cancelMutex);
        if (impl_->currentCancelFlag) {
            impl_->currentCancelFlag->store(true, std::memory_order_release);
        }
        impl_->currentCancelFlag = newFlag;
    }
    impl_->lrclibClient.CancelActiveRequests();

    auto weak = impl_->weak_from_this();
    impl_->EnqueueTask([weak, seq, cancelFlag = std::move(newFlag), track, preferOriginalScript]() mutable {
        if (auto self = weak.lock()) {
            self->ProcessLyricsRequest(seq, std::move(cancelFlag), std::move(track), preferOriginalScript);
        }
    });
}

void LyricsManager::CycleAlternateAsync(const std::string& trackKey) {
    if (trackKey.empty()) {
        return;
    }

    auto weak = impl_->weak_from_this();
    impl_->EnqueueTask([weak, trackKey]() {
        auto self = weak.lock();
        if (!self || !self->running.load(std::memory_order_relaxed)) {
            return;
        }

        core::MediaTrackInfo trackInfo;
        core::LyricsDocument updatedDoc;
        std::string statusTag;
        bool hasDoc = false;
        bool hasMultiple = false;

        {
            std::scoped_lock lock(self->sessionMutex);
            auto it = self->sessionsByTrackKey.find(trackKey);
            if (it == self->sessionsByTrackKey.end() || it->second.candidates.empty()) {
                return;
            }
            auto& session = it->second;
            trackInfo = session.track;
            if (session.candidates.size() > 1) {
                session.activeIndex = (session.activeIndex + 1) % session.candidates.size();
                hasMultiple = true;
            }
            updatedDoc = session.BuildActiveDocument();
            statusTag = hasMultiple
                ? ("Alt: " + session.candidates[session.activeIndex].info.label)
                : "No alternate versions";
            hasDoc = true;
        }

        if (!hasDoc) {
            return;
        }

        if (hasMultiple) {
            self->localCache.UpdateSelectionAndOffset(
                trackInfo.artist,
                trackInfo.title,
                trackInfo.durationMs,
                std::nullopt,
                updatedDoc.activeCandidateId);
        }

        self->PostStatusChanged(trackKey, false, std::move(statusTag));
        self->PostLyricsReady(std::move(updatedDoc));
    });
}

void LyricsManager::SetTrackOffsetMs(const std::string& trackKey, std::int32_t offsetMs) {
    if (trackKey.empty()) {
        return;
    }

    core::MediaTrackInfo trackInfo;
    std::optional<core::LyricsDocument> updatedDoc;
    {
        std::scoped_lock lock(impl_->sessionMutex);
        auto it = impl_->sessionsByTrackKey.find(trackKey);
        if (it == impl_->sessionsByTrackKey.end()) {
            return;
        }
        it->second.offsetMs = offsetMs;
        trackInfo = it->second.track;
        updatedDoc = it->second.BuildActiveDocument();
    }

    if (updatedDoc.has_value()) {
        impl_->PostLyricsReady(std::move(*updatedDoc));
    }

    auto weak = impl_->weak_from_this();
    impl_->EnqueueTask([weak, trackInfo = std::move(trackInfo), offsetMs]() {
        auto self = weak.lock();
        if (!self) {
            return;
        }
        self->localCache.UpdateSelectionAndOffset(
            trackInfo.artist,
            trackInfo.title,
            trackInfo.durationMs,
            offsetMs,
            std::nullopt);
    });
}

} // namespace lyrx::lyrics
