#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace lyrx::lyrics {

struct LrclibRecord {
    std::int64_t id = 0;
    std::string trackName;
    std::string artistName;
    std::string albumName;
    std::int64_t durationMs = 0;
    bool instrumental = false;
    std::string lyricsfileYaml;
    std::string syncedLyrics;
    std::string plainLyrics;
    bool fromExactGet = false;
};

class LrclibClient {
public:
    static constexpr const char* kUserAgent = "Lyrx/1.0 (https://github.com/lyrx/lyrx)";

    LrclibClient();
    ~LrclibClient();

    LrclibClient(const LrclibClient&) = delete;
    LrclibClient& operator=(const LrclibClient&) = delete;

    // Cancels any in-flight WinHTTP request on this client instance.
    void CancelActiveRequests();

    // Calls GET https://lrclib.net/api/get with track/artist/album/duration.
    [[nodiscard]] core::Result<LrclibRecord> GetExact(
        const core::MediaTrackInfo& track,
        const std::atomic<bool>& cancelFlag);

    // Calls GET https://lrclib.net/api/search?track_name=...&artist_name=...
    [[nodiscard]] core::Result<std::vector<LrclibRecord>> Search(
        const core::MediaTrackInfo& track,
        const std::atomic<bool>& cancelFlag);

    // Calls GET https://lrclib.net/api/search?q=... for fuzzy fallback (Pass 3).
    [[nodiscard]] core::Result<std::vector<LrclibRecord>> SearchByQuery(
        std::string_view queryText,
        const std::atomic<bool>& cancelFlag);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::lyrics
