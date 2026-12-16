#include "lyrics/LyricsManager.hpp"

#include "core/Logger.hpp"
#include "lyrics/LocalCache.hpp"
#include "lyrics/LocalLyricsLoader.hpp"
#include "lyrics/LrclibClient.hpp"
#include "lyrics/LyricsParser.hpp"
#include "lyrics/ScriptScorer.hpp"
#include "media/MetadataSanitizer.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <fstream>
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
    float scrollSpeedMultiplier = 1.0f;
    bool fromLocal = false;

    [[nodiscard]] core::LyricsDocument BuildActiveDocument() const {
        if (candidates.empty() || activeIndex >= candidates.size()) {
            core::LyricsDocument empty;
            empty.trackKey = track.trackKey;
            empty.offsetMs = offsetMs;
            empty.durationMs = track.durationMs;
            empty.scrollSpeedMultiplier = scrollSpeedMultiplier;
            return empty;
        }

        core::LyricsDocument doc = candidates[activeIndex].document;
        doc.trackKey = track.trackKey;
        doc.offsetMs = offsetMs;
        doc.scrollSpeedMultiplier = scrollSpeedMultiplier;
        if (doc.durationMs <= 0) {
            doc.durationMs = (candidates[activeIndex].info.durationMs > 0)
                                 ? candidates[activeIndex].info.durationMs
                                 : track.durationMs;
        }
        doc.activeCandidateId = candidates[activeIndex].info.id;
        doc.alternates.clear();
        doc.alternates.reserve(candidates.size());
        for (const auto& c : candidates) {
            doc.alternates.push_back(c.info);
        }
        return doc;
    }
};

std::string SanitizeFilenameComponent(std::string_view input) {
    std::string out;
    out.reserve(input.size());
    for (unsigned char ch : input) {
        if (ch < 0x20 || ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
            ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    return out;
}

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
    bool activePreferNativeEvenIfUnsynced = false;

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
        bool preferOriginalScript,
        bool preferNativeEvenIfUnsynced) {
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

        // Read existing cache entry once to recover any persisted offset/speed/candidate choice.
        const auto existingCache = localCache.Load(track.artist, track.title, track.durationMs);
        const std::int32_t persistedOffset = existingCache.ok() ? existingCache.value().offsetMs : 0;
        const float persistedSpeed = existingCache.ok() ? existingCache.value().scrollSpeedMultiplier : 1.0f;
        const std::string persistedCandidateId = existingCache.ok() ? existingCache.value().activeCandidateId : std::string{};

        // 1. Local lyrics folder override.
        if (auto localRes = localLoader.LoadForTrack(track); localRes.ok() && !localRes.value().candidates.empty()) {
            if (IsCancelled(seq, cancelFlag)) {
                return;
            }

            SessionTrackData session;
            session.track = track;
            session.offsetMs = persistedOffset;
            session.scrollSpeedMultiplier = persistedSpeed;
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
            session.scrollSpeedMultiplier = cached.scrollSpeedMultiplier;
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
                    false,
                    1.0,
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
                const auto ranked = ScriptScorer::RankCandidates(
                    scoreInputs, track.durationMs, preferOriginalScript, preferNativeEvenIfUnsynced);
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

            LYRX_LOG_INFO("Lyrics", "Loaded cached lyrics for '{}' (candidate={}, offset={}ms, speed={:.2f}x)",
                          track.trackKey, doc.activeCandidateId, doc.offsetMs, doc.scrollSpeedMultiplier);
            PostStatusChanged(track.trackKey, false, doc.isEstimatedScroll ? "Estimated scroll" : "Cached");
            PostLyricsReady(std::move(doc));
            return;
        }

        if (IsCancelled(seq, cancelFlag)) {
            return;
        }

        // 3. 3-Pass LRCLIB online fetch:
        //    Pass (a): /api/get with cleaned title + primary artist
        //    Pass (b): if 404 or only plainLyrics returned, /api/search?track_name=...&artist_name=...
        //    Pass (c): if still no synced result, /api/search?q=<clean_title> with fuzzy matching & +/-12s tolerance
        core::MediaTrackInfo queryTrack = track;
        const std::string primaryArtist = media::MetadataSanitizer::ExtractPrimaryArtist(track.artist);
        if (!primaryArtist.empty()) {
            queryTrack.artist = primaryArtist;
        }

        std::vector<LrclibRecord> rawRecords;
        auto appendRecord = [&](LrclibRecord&& rec) {
            const bool duplicate = std::any_of(rawRecords.begin(), rawRecords.end(), [&](const LrclibRecord& existing) {
                return existing.id != 0 && existing.id == rec.id;
            });
            if (!duplicate) {
                rawRecords.push_back(std::move(rec));
            }
        };
        auto hasAnySynced = [&]() {
            return std::any_of(rawRecords.begin(), rawRecords.end(), [](const LrclibRecord& r) {
                return !r.lyricsfileYaml.empty() || !r.syncedLyrics.empty();
            });
        };

        auto exactRes = lrclibClient.GetExact(queryTrack, *cancelFlag);
        if (IsCancelled(seq, cancelFlag)) {
            return;
        }
        bool exactNeedsSearch = !exactRes.ok();
        if (exactRes.ok()) {
            const bool exactOnlyPlain = exactRes.value().lyricsfileYaml.empty() && exactRes.value().syncedLyrics.empty();
            exactNeedsSearch = exactOnlyPlain;
            appendRecord(std::move(exactRes.value()));
        }

        if (exactNeedsSearch || preferOriginalScript) {
            auto searchRes = lrclibClient.Search(queryTrack, *cancelFlag);
            if (IsCancelled(seq, cancelFlag)) {
                return;
            }
            if (searchRes.ok()) {
                for (auto& rec : searchRes.value()) {
                    appendRecord(std::move(rec));
                }
            }
        }

        bool usedFuzzyPass = false;
        if (!hasAnySynced()) {
            usedFuzzyPass = true;
            auto fuzzyRes = lrclibClient.SearchByQuery(queryTrack.title, *cancelFlag);
            if (IsCancelled(seq, cancelFlag)) {
                return;
            }
            if (fuzzyRes.ok()) {
                for (auto& rec : fuzzyRes.value()) {
                    const double sim = ScriptScorer::ComputeFuzzyTitleSimilarity(queryTrack.title, rec.trackName);
                    if (sim < 0.50) {
                        continue;
                    }
                    if (track.durationMs > 0 && rec.durationMs > 0 &&
                        std::abs(rec.durationMs - track.durationMs) > ScriptScorer::kWideDurationToleranceMs) {
                        continue;
                    }
                    appendRecord(std::move(rec));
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
            if (doc.durationMs <= 0) {
                doc.durationMs = parseDuration;
            }
            const core::ScriptType script = ScriptScorer::DetectDocumentScript(doc);
            const double titleSim = ScriptScorer::ComputeFuzzyTitleSimilarity(queryTrack.title, rec.trackName);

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
                rec.instrumental,
                titleSim,
                usedFuzzyPass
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
            empty.durationMs = track.durationMs;
            empty.scrollSpeedMultiplier = persistedSpeed;
            PostStatusChanged(track.trackKey, false, "No lyrics found");
            PostLyricsReady(std::move(empty));
            return;
        }

        const auto rankedIndices = ScriptScorer::RankCandidates(
            scoreInputs, track.durationMs, preferOriginalScript, preferNativeEvenIfUnsynced);

        SessionTrackData session;
        session.track = track;
        session.offsetMs = persistedOffset;
        session.scrollSpeedMultiplier = persistedSpeed;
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
        cacheEntry.scrollSpeedMultiplier = session.scrollSpeedMultiplier;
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

        LYRX_LOG_INFO("Lyrics", "Fetched {} LRCLIB candidate(s) for '{}'; selected={} ({}, dur={}ms)",
                      doc.alternates.size(), track.trackKey, doc.activeCandidateId,
                      SyncKindShortLabel(doc.syncKind), doc.durationMs);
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

void LyricsManager::RequestLyricsAsync(
    const core::MediaTrackInfo& track,
    bool preferOriginalScript,
    bool preferNativeEvenIfUnsynced) {
    {
        std::scoped_lock lock(impl_->activeTrackMutex);
        if (!track.trackKey.empty() &&
            track.trackKey == impl_->activeRequestTrackKey &&
            preferOriginalScript == impl_->activePreferOriginalScript &&
            preferNativeEvenIfUnsynced == impl_->activePreferNativeEvenIfUnsynced) {
            // Avoid restarting the pipeline when SMTC fires a second OnTrackChanged with decoded album art.
            return;
        }
        impl_->activeRequestTrackKey = track.trackKey;
        impl_->activePreferOriginalScript = preferOriginalScript;
        impl_->activePreferNativeEvenIfUnsynced = preferNativeEvenIfUnsynced;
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
    impl_->EnqueueTask([weak, seq, cancelFlag = std::move(newFlag), track, preferOriginalScript, preferNativeEvenIfUnsynced]() mutable {
        if (auto self = weak.lock()) {
            self->ProcessLyricsRequest(seq, std::move(cancelFlag), std::move(track), preferOriginalScript, preferNativeEvenIfUnsynced);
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

void LyricsManager::SetTrackScrollSpeed(const std::string& trackKey, float speedMultiplier) {
    if (trackKey.empty()) {
        return;
    }

    const float clampedSpeed = std::clamp(speedMultiplier, 0.5f, 2.0f);
    core::MediaTrackInfo trackInfo;
    std::optional<core::LyricsDocument> updatedDoc;
    {
        std::scoped_lock lock(impl_->sessionMutex);
        auto it = impl_->sessionsByTrackKey.find(trackKey);
        if (it == impl_->sessionsByTrackKey.end()) {
            return;
        }
        it->second.scrollSpeedMultiplier = clampedSpeed;
        trackInfo = it->second.track;
        updatedDoc = it->second.BuildActiveDocument();
    }

    if (updatedDoc.has_value()) {
        impl_->PostLyricsReady(std::move(*updatedDoc));
    }

    auto weak = impl_->weak_from_this();
    impl_->EnqueueTask([weak, trackInfo = std::move(trackInfo), clampedSpeed]() {
        auto self = weak.lock();
        if (!self) {
            return;
        }
        self->localCache.UpdateSelectionAndOffset(
            trackInfo.artist,
            trackInfo.title,
            trackInfo.durationMs,
            std::nullopt,
            std::nullopt,
            clampedSpeed);
    });
}

void LyricsManager::SaveTapSyncedLrcAsync(
    const std::string& trackKey,
    std::vector<core::LyricLine> stampedLines) {
    if (trackKey.empty() || stampedLines.empty()) {
        return;
    }

    auto weak = impl_->weak_from_this();
    impl_->EnqueueTask([weak, trackKey, stampedLines = std::move(stampedLines)]() {
        auto self = weak.lock();
        if (!self || !self->running.load(std::memory_order_relaxed)) {
            return;
        }

        core::MediaTrackInfo trackInfo;
        {
            std::scoped_lock lock(self->sessionMutex);
            auto it = self->sessionsByTrackKey.find(trackKey);
            if (it == self->sessionsByTrackKey.end()) {
                return;
            }
            trackInfo = it->second.track;
        }

        const std::filesystem::path dir = self->localLoader.GetLocalDir();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        if (ec) {
            LYRX_LOG_ERROR("Lyrics", "Failed to create local_lyrics dir for Tap-to-Sync");
            return;
        }

        const std::string safeArtist = SanitizeFilenameComponent(trackInfo.artist);
        const std::string safeTitle = SanitizeFilenameComponent(trackInfo.title);
        const std::string baseName = safeArtist.empty() ? safeTitle : (safeArtist + " - " + safeTitle);
        if (baseName.empty()) {
            return;
        }

        const std::filesystem::path outPath = dir / std::filesystem::path(baseName + ".lrc");
        const std::string lrcPayload = LyricsParser::FormatLrc(stampedLines, trackInfo.title, trackInfo.artist);
        {
            std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
            if (!out.is_open()) {
                LYRX_LOG_ERROR("Lyrics", "Failed to write Tap-to-Sync LRC file");
                return;
            }
            out.write(lrcPayload.data(), static_cast<std::streamsize>(lrcPayload.size()));
            out.flush();
        }

        LYRX_LOG_INFO("Lyrics", "Saved Tap-to-Sync LRC: {} ({} lines)", outPath.string(), stampedLines.size());

        // Reload immediately as synced local lyrics.
        if (auto localRes = self->localLoader.LoadForTrack(trackInfo);
            localRes.ok() && !localRes.value().candidates.empty()) {
            SessionTrackData session;
            session.track = trackInfo;
            session.offsetMs = 0;
            session.scrollSpeedMultiplier = 1.0f;
            session.fromLocal = true;
            for (auto& lc : localRes.value().candidates) {
                session.candidates.push_back(SessionCandidate{
                    std::move(lc.info),
                    std::move(lc.document)
                });
            }
            core::LyricsDocument doc = session.BuildActiveDocument();
            {
                std::scoped_lock lock(self->sessionMutex);
                self->sessionsByTrackKey[trackKey] = std::move(session);
            }
            self->PostStatusChanged(trackKey, false, "Local (Tap-Synced)");
            self->PostLyricsReady(std::move(doc));
        }
    });
}

} // namespace lyrx::lyrics
