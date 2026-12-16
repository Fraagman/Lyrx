#include "core/Interfaces.hpp"
#include "core/Types.hpp"
#include "lyrics/LocalCache.hpp"
#include "lyrics/LocalLyricsLoader.hpp"
#include "lyrics/LyricsManager.hpp"
#include "lyrics/LyricsParser.hpp"
#include "lyrics/ScriptScorer.hpp"
#include "media/AccentExtractor.hpp"
#include "media/MetadataSanitizer.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace {

void CheckImpl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "Check failed at line " << line << ": " << expr << '\n';
        std::exit(1);
    }
}

#define LYRX_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __LINE__)

std::string U8(const char8_t* s) {
    return std::string(reinterpret_cast<const char*>(s));
}

// Minimal valid 2x2 uncompressed 24-bit BMP (bright cyan + dark background) for WIC decode testing.
std::vector<std::uint8_t> BuildTestBmp2x2Cyan() {
    // 2x2 pixels, 24bpp BGR, each row padded to 4 bytes: 2*3 = 6 bytes + 2 padding = 8 bytes/row => 16 bytes pixel data.
    std::vector<std::uint8_t> bmp(54 + 16, 0);
    bmp[0] = 'B';
    bmp[1] = 'M';
    const std::uint32_t fileSize = static_cast<std::uint32_t>(bmp.size());
    bmp[2] = static_cast<std::uint8_t>(fileSize & 0xFF);
    bmp[3] = static_cast<std::uint8_t>((fileSize >> 8) & 0xFF);
    bmp[10] = 54; // pixel offset
    bmp[14] = 40; // DIB header size
    bmp[18] = 2;  // width = 2
    bmp[22] = 2;  // height = 2 (bottom-up)
    bmp[26] = 1;  // planes
    bmp[28] = 24; // bpp

    // Row 0 (bottom): (B=230, G=180, R=30), (B=220, G=170, R=25)
    bmp[54 + 0] = 230; bmp[54 + 1] = 180; bmp[54 + 2] = 30;
    bmp[54 + 3] = 220; bmp[54 + 4] = 170; bmp[54 + 5] = 25;
    // Row 1 (top): (B=20, G=20, R=20), (B=240, G=190, R=35)
    bmp[54 + 8] = 20;  bmp[54 + 9] = 20;  bmp[54 + 10] = 20;
    bmp[54 + 11] = 240; bmp[54 + 12] = 190; bmp[54 + 13] = 35;
    return bmp;
}

void TestMetadataSanitizer() {
    using lyrx::media::MetadataSanitizer;

    {
        const auto m = MetadataSanitizer::Sanitize(
            "Arijit Singh - Tum Hi Ho (Official Music Video) [4K] | T-Series",
            "T-Series - Topic");
        LYRX_CHECK(m.artist == "Arijit Singh");
        LYRX_CHECK(m.title == "Tum Hi Ho");
        LYRX_CHECK(m.trackKey == "arijit_singh::tum_hi_ho");
    }

    {
        const auto m = MetadataSanitizer::Sanitize(
            "Arijit Singh - Tum Hi Ho (Official Audio) [Lyrics]",
            "YouTube");
        LYRX_CHECK(m.artist == "Arijit Singh");
        LYRX_CHECK(m.title == "Tum Hi Ho");
        LYRX_CHECK(m.trackKey == "arijit_singh::tum_hi_ho");
    }

    {
        const auto m = MetadataSanitizer::Sanitize(
            "ArtistVEVO - My Song - Full Song (Remastered 2023)",
            "Google Chrome");
        LYRX_CHECK(m.artist == "Artist");
        LYRX_CHECK(m.title == "My Song");
    }

    {
        const std::string enDashTitle = U8(u8"YOASOBI \u2013 \u30a2\u30a4\u30c9\u30eb (Official MV)");
        const auto m = MetadataSanitizer::Sanitize(enDashTitle, "");
        LYRX_CHECK(m.artist == "YOASOBI");
        LYRX_CHECK(m.title == U8(u8"\u30a2\u30a4\u30c9\u30eb"));
        LYRX_CHECK(!m.trackKey.empty());
    }

    // Bollywood / Hindi noise stripping + primary artist extraction
    {
        const auto m = MetadataSanitizer::Sanitize(
            "Tum Hi Ho (From \"Aashiqui 2\") Full Video Song [4K] | T-Series",
            "Arijit Singh");
        LYRX_CHECK(m.title == "Tum Hi Ho");
        LYRX_CHECK(m.artist == "Arijit Singh");
        LYRX_CHECK(m.primaryArtist == "Arijit Singh");
    }

    {
        const auto m = MetadataSanitizer::Sanitize(
            "Kesariya (From \"Brahmastra\") Lyrical - Jhankar Remastered | Zee Music",
            "Pritam, Arijit Singh & Amitabh Bhattacharya");
        LYRX_CHECK(m.title == "Kesariya");
        LYRX_CHECK(m.primaryArtist == "Pritam");
    }

    {
        const auto m = MetadataSanitizer::Sanitize(
            "Movie: Sholay | Yeh Dosti Hum Nahi Todenge - Original Motion Picture Soundtrack HD | Saregama",
            "Kishore Kumar feat. Manna Dey");
        LYRX_CHECK(m.title == "Yeh Dosti Hum Nahi Todenge");
        LYRX_CHECK(m.primaryArtist == "Kishore Kumar");
    }
}

void TestAccentExtractor() {
    using lyrx::media::AccentExtractor;

    // 1. Direct ImageBuffer accent extraction
    lyrx::core::ImageBuffer img;
    img.width = 4;
    img.height = 4;
    img.bgraPixels.resize(4 * 4 * 4, 0);
    for (std::size_t i = 0; i < 16; ++i) {
        const std::size_t off = i * 4;
        if (i < 4) {
            // Dark gray pixels
            img.bgraPixels[off + 0] = 20;
            img.bgraPixels[off + 1] = 20;
            img.bgraPixels[off + 2] = 20;
            img.bgraPixels[off + 3] = 255;
        } else {
            // Vibrant coral-orange BGRA
            img.bgraPixels[off + 0] = 60;
            img.bgraPixels[off + 1] = 110;
            img.bgraPixels[off + 2] = 240;
            img.bgraPixels[off + 3] = 255;
        }
    }
    const auto accent = AccentExtractor::ExtractAccentColor(img);
    LYRX_CHECK(accent.has_value());
    LYRX_CHECK(accent->r > accent->b);
    LYRX_CHECK(accent->a == 1.0f);

    // 2. WIC decode from encoded BMP bytes
    const auto bmp = BuildTestBmp2x2Cyan();
    const auto decoded = AccentExtractor::ExtractFromEncodedBytes(bmp.data(), bmp.size(), 64);
    LYRX_CHECK(decoded.ok());
    LYRX_CHECK(decoded.value().thumbnail.width == 2);
    LYRX_CHECK(decoded.value().thumbnail.height == 2);
    LYRX_CHECK(decoded.value().thumbnail.bgraPixels.size() == 16);
    LYRX_CHECK(decoded.value().thumbnail.generationId > 0);
    LYRX_CHECK(decoded.value().hasAccentColor);
    LYRX_CHECK(decoded.value().accentColor.b > decoded.value().accentColor.r);
}

void TestLyricsParser() {
    using lyrx::core::LyricsSyncKind;
    using lyrx::lyrics::LyricsParser;

    // 1. LRCLIB lyricsfile YAML with word-sync & overlapping vocals
    const std::string yaml = R"(
version: 1
hasWordSync: true
lines:
  - text: "First lead line"
    start_ms: 1000
    end_ms: 4000
    words:
      - text: "First "
        start_ms: 1000
        end_ms: 1800
      - text: "lead "
        start_ms: 1800
        end_ms: 2600
      - text: "line"
        start_ms: 2600
        end_ms: 4000
  - start_ms: 2500
    end_ms: 4500
    words:
      - text: "Backing"
        start_ms: 2500
        end_ms: 3400
      - text: "vocal"
        start_ms: 3400
        end_ms: 4500
)";
    const auto yamlRes = LyricsParser::ParseLyricsfileYaml(yaml, 180000);
    LYRX_CHECK(yamlRes.ok());
    const auto& yDoc = yamlRes.value();
    LYRX_CHECK(yDoc.syncKind == LyricsSyncKind::WordSynced);
    LYRX_CHECK(!yDoc.isEstimatedScroll);
    LYRX_CHECK(yDoc.lines.size() == 2);
    LYRX_CHECK(yDoc.lines[0].text == "First lead line");
    LYRX_CHECK(yDoc.lines[0].startMs == 1000);
    LYRX_CHECK(yDoc.lines[0].endMs == 4000); // Overlapping vocal end_ms preserved!
    LYRX_CHECK(yDoc.lines[0].words.size() == 3);
    LYRX_CHECK(yDoc.lines[1].text == "Backing vocal");
    LYRX_CHECK(yDoc.lines[1].startMs == 2500);
    LYRX_CHECK(yDoc.lines[1].endMs == 4500);

    // Malformed YAML should fail gracefully without aborting.
    const auto badYaml = LyricsParser::ParseLyricsfileYaml("lines: [unterminated", 10000);
    LYRX_CHECK(!badYaml.ok());

    // 2. Enhanced LRC
    const std::string enhancedLrc =
        "[ar:Test Artist]\n"
        "[00:12.34]<00:12.34>Hel<00:12.60>lo <00:13.00>world<00:13.50>\n"
        "[00:15.00]<00:15.00>Next <00:15.50>line\n";
    const auto enhRes = LyricsParser::ParseLrc(enhancedLrc, 60000);
    LYRX_CHECK(enhRes.ok());
    const auto& eDoc = enhRes.value();
    LYRX_CHECK(eDoc.syncKind == LyricsSyncKind::WordSynced);
    LYRX_CHECK(eDoc.lines.size() == 2);
    LYRX_CHECK(eDoc.lines[0].text == "Hello world");
    LYRX_CHECK(eDoc.lines[0].startMs == 12340);
    LYRX_CHECK(eDoc.lines[0].endMs == 13500);
    LYRX_CHECK(eDoc.lines[0].words.size() == 3);
    LYRX_CHECK(eDoc.lines[0].words[0].text == "Hel");
    LYRX_CHECK(eDoc.lines[0].words[0].startMs == 12340);
    LYRX_CHECK(eDoc.lines[0].words[0].endMs == 12600);
    LYRX_CHECK(eDoc.lines[0].words[1].text == "lo ");
    LYRX_CHECK(eDoc.lines[0].words[2].text == "world");
    LYRX_CHECK(eDoc.lines[0].words[2].endMs == 13500);

    // 3. Standard LRC (multi-timestamp + offset + instrumental empty tag)
    const std::string stdLrc =
        "[ti:Demo]\n"
        "[offset:-200]\n"
        "[00:10.00][00:40.00] Chorus line\n"
        "[00:20.50] Verse line\n"
        "[00:30.00]\n";
    const auto stdRes = LyricsParser::ParseLrc(stdLrc, 50000);
    LYRX_CHECK(stdRes.ok());
    const auto& sDoc = stdRes.value();
    LYRX_CHECK(sDoc.syncKind == LyricsSyncKind::LineSynced);
    LYRX_CHECK(!sDoc.isEstimatedScroll);
    LYRX_CHECK(sDoc.offsetMs == -200);
    LYRX_CHECK(sDoc.lines.size() == 4);
    LYRX_CHECK(sDoc.lines[0].startMs == 10000);
    LYRX_CHECK(sDoc.lines[0].endMs == 20500);
    LYRX_CHECK(sDoc.lines[1].startMs == 20500);
    LYRX_CHECK(sDoc.lines[2].isInstrumental);
    LYRX_CHECK(sDoc.lines[3].startMs == 40000);
    LYRX_CHECK(sDoc.lines[3].endMs == 50000);

    // 4. Plain text weighted vocal-window estimator (10% intro / 8% outro, char weighting, stanza pause)
    const std::string plain = "Line one\n\nLine two is much longer\nLine three\n";
    const auto plainRes = LyricsParser::ParsePlainText(plain, 30000);
    LYRX_CHECK(plainRes.ok());
    const auto& pDoc = plainRes.value();
    LYRX_CHECK(pDoc.syncKind == LyricsSyncKind::Plain);
    LYRX_CHECK(pDoc.isEstimatedScroll);
    LYRX_CHECK(pDoc.durationMs == 30000);
    LYRX_CHECK(pDoc.lines.size() == 3);
    // 10% of 30000ms = 3000ms intro buffer
    LYRX_CHECK(pDoc.lines[0].startMs == 3000);
    LYRX_CHECK(!pDoc.lines[0].hasStanzaBreakBefore);
    LYRX_CHECK(pDoc.lines[1].hasStanzaBreakBefore);
    // Blank line adds a stanza pause between line 0 and line 1
    LYRX_CHECK(pDoc.lines[1].startMs > pDoc.lines[0].endMs);
    // Longer line gets more active duration than shorter line
    LYRX_CHECK((pDoc.lines[1].endMs - pDoc.lines[1].startMs) > (pDoc.lines[2].endMs - pDoc.lines[2].startMs));
    // 8% outro buffer of 30000ms = 2400ms => ends at 27600ms
    LYRX_CHECK(pDoc.lines[2].endMs == 27600);

    // 4b. LRC formatter preserves timestamps cleanly for Tap-to-Sync save
    const std::string formatted = LyricsParser::FormatLrc(pDoc.lines, "Demo Track", "Demo Artist");
    LYRX_CHECK(formatted.find("[ti:Demo Track]") != std::string::npos);
    LYRX_CHECK(formatted.find("[00:03.00] Line one") != std::string::npos);
    const auto reparsed = LyricsParser::ParseLrc(formatted, 30000);
    LYRX_CHECK(reparsed.ok());
    LYRX_CHECK(reparsed.value().syncKind == LyricsSyncKind::LineSynced);
    LYRX_CHECK(reparsed.value().lines.size() == 3);

    // 5. ParseBest priority: YAML > LRC > Plain
    const auto bestRes = LyricsParser::ParseBest(yaml, stdLrc, plain, 180000);
    LYRX_CHECK(bestRes.ok());
    LYRX_CHECK(bestRes.value().syncKind == LyricsSyncKind::WordSynced);
}

void TestScriptScorer() {
    using lyrx::core::LyricsSyncKind;
    using lyrx::core::ScriptType;
    using lyrx::lyrics::CandidateScoreInput;
    using lyrx::lyrics::ScriptScorer;

    LYRX_CHECK(ScriptScorer::DetectScript("Hello world") == ScriptType::Latin);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u0924\u0941\u092e \u0939\u0940 \u0939\u094b")) == ScriptType::Devanagari);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u591c\u306b\u99c6\u3051\u308b")) == ScriptType::Cjk);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\uc544\ubb34\ub178\ub798")) == ScriptType::Hangul);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u064a\u0627 \u0644\u064a\u0644 \u064a\u0627 \u0639\u064a\u0646")) == ScriptType::Arabic);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u041f\u0440\u0438\u0432\u0435\u0442 \u043c\u0438\u0440")) == ScriptType::Cyrillic);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u0ba4\u0bae\u0bbf\u0bb4\u0bcd \u0baa\u0bbe\u0b9f\u0bb2\u0bcd")) == ScriptType::Tamil);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u0986\u09ae\u09be\u09b0 \u09b8\u09cb\u09a8\u09be\u09b0")) == ScriptType::Bengali);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"\u0a38\u0a24 \u0a38\u0a4d\u0a30\u0a40 \u0a05\u0a15\u0a3e\u0a32")) == ScriptType::Gurmukhi);
    LYRX_CHECK(ScriptScorer::DetectScript(U8(u8"Hello \u0928\u092e\u0938\u094d\u0924\u0947")) == ScriptType::Mixed);

    // Native Devanagari/CJK/Hangul/Arabic must outrank romanized Latin when preferOriginalScript == true and duration within +/-3s.
    const std::int64_t targetDur = 240000;
    for (ScriptType nativeScript : {ScriptType::Devanagari, ScriptType::Cjk, ScriptType::Hangul, ScriptType::Arabic}) {
        std::vector<CandidateScoreInput> candidates = {
            {"romanized_word", LyricsSyncKind::WordSynced, ScriptType::Latin, 240000, true, false},
            {"native_line", LyricsSyncKind::LineSynced, nativeScript, 241500, false, false},
            {"native_word", LyricsSyncKind::WordSynced, nativeScript, 241000, false, false},
            {"native_far_dur", LyricsSyncKind::WordSynced, nativeScript, 260000, true, false}
        };

        const auto ranked = ScriptScorer::RankCandidates(candidates, targetDur, true);
        LYRX_CHECK(ranked.size() == 4);
        LYRX_CHECK(candidates[ranked[0]].id == "native_word");
        LYRX_CHECK(candidates[ranked[1]].id == "native_line");
        LYRX_CHECK(candidates[ranked[2]].id == "romanized_word");
        LYRX_CHECK(candidates[ranked[3]].id == "native_far_dur");

        // When preferOriginalScript is false, WordSynced wins over LineSynced regardless of script.
        const auto rankedNeutral = ScriptScorer::RankCandidates(candidates, targetDur, false);
        LYRX_CHECK(candidates[rankedNeutral[0]].syncKind == LyricsSyncKind::WordSynced);
    }

    // Sync-first guarantee: synced Latin outranks unsynced Devanagari by default,
    // unless preferNativeEvenIfUnsynced == true.
    {
        std::vector<CandidateScoreInput> candidates = {
            {"unsynced_hindi", LyricsSyncKind::Plain, ScriptType::Devanagari, 240000, true, false, 1.0, false},
            {"synced_romanized", LyricsSyncKind::LineSynced, ScriptType::Latin, 240500, true, false, 1.0, false}
        };

        const auto syncFirst = ScriptScorer::RankCandidates(candidates, targetDur, true, false);
        LYRX_CHECK(candidates[syncFirst[0]].id == "synced_romanized");

        const auto nativeFirst = ScriptScorer::RankCandidates(candidates, targetDur, true, true);
        LYRX_CHECK(candidates[nativeFirst[0]].id == "unsynced_hindi");

        LYRX_CHECK(ScriptScorer::ComputeFuzzyTitleSimilarity("Tum Hi Ho", "Tum Hi Ho (From Aashiqui 2)") > 0.70);
    }
}

class SyncTestDispatcher final : public lyrx::core::IAppDispatcher {
public:
    bool PostUiTask(std::function<void()> task) override {
        if (task) {
            task();
        }
        return true;
    }
};

class TestLyricsObserver final : public lyrx::core::ILyricsObserver {
public:
    void OnLyricsReady(const lyrx::core::LyricsDocument& document) override {
        std::scoped_lock lock(mutex_);
        lastDoc_ = document;
        ++readyCount_;
        cv_.notify_all();
    }

    void OnLyricsStatusChanged(const std::string& trackKey, bool loading, const std::string& statusTag) override {
        std::scoped_lock lock(mutex_);
        lastTrackKey_ = trackKey;
        lastLoading_ = loading;
        lastStatus_ = statusTag;
    }

    lyrx::core::LyricsDocument WaitForReadyCount(int expectedCount) {
        std::unique_lock lock(mutex_);
        const bool ok = cv_.wait_for(lock, std::chrono::seconds(5), [&]() {
            return readyCount_ >= expectedCount;
        });
        LYRX_CHECK(ok);
        return lastDoc_;
    }

private:
    std::mutex mutex_;
    std::condition_variable cv_;
    int readyCount_ = 0;
    lyrx::core::LyricsDocument lastDoc_{};
    std::string lastTrackKey_;
    bool lastLoading_ = false;
    std::string lastStatus_;
};

void TestLocalLoaderCacheAndManager() {
    namespace fs = std::filesystem;
    const fs::path tempRoot = fs::temp_directory_path() / "lyrx_lyrics_media_test";
    std::error_code ec;
    fs::remove_all(tempRoot, ec);
    const fs::path localDir = tempRoot / "local_lyrics";
    const fs::path cacheDir = tempRoot / "cache";
    fs::create_directories(localDir, ec);
    fs::create_directories(cacheDir, ec);

    // Create two local files for the same song so we test priority & CycleAlternateAsync.
    {
        std::ofstream out(localDir / "Test Artist - Test Song.lyricsfile.yaml", std::ios::binary);
        out << "hasWordSync: true\nlines:\n  - text: \"Word line\"\n    start_ms: 1000\n    end_ms: 3000\n    words:\n      - text: \"Word \"\n        start_ms: 1000\n        end_ms: 1800\n      - text: \"line\"\n        start_ms: 1800\n        end_ms: 3000\n";
    }
    {
        std::ofstream out(localDir / "Test Song.lrc", std::ios::binary);
        out << "[00:02.00] Fallback LRC line\n";
    }

    lyrx::core::MediaTrackInfo track;
    track.artist = "Test Artist";
    track.title = "Test Song";
    track.trackKey = "test_artist::test_song";
    track.durationMs = 120000;

    SyncTestDispatcher dispatcher;
    TestLyricsObserver observer;
    lyrx::lyrics::LyricsManager manager(dispatcher, localDir, cacheDir);
    LYRX_CHECK(manager.Start(&observer).ok());

    manager.RequestLyricsAsync(track, true);
    auto doc1 = observer.WaitForReadyCount(1);
    LYRX_CHECK(doc1.trackKey == track.trackKey);
    LYRX_CHECK(doc1.syncKind == lyrx::core::LyricsSyncKind::WordSynced);
    LYRX_CHECK(doc1.alternates.size() == 2);

    manager.SetTrackOffsetMs(track.trackKey, 300);
    auto doc2 = observer.WaitForReadyCount(2);
    LYRX_CHECK(doc2.offsetMs == 300);

    manager.CycleAlternateAsync(track.trackKey);
    auto doc3 = observer.WaitForReadyCount(3);
    LYRX_CHECK(doc3.syncKind == lyrx::core::LyricsSyncKind::LineSynced);
    LYRX_CHECK(doc3.offsetMs == 300);

    manager.Stop();

    // Verify LocalCache persisted offset and selected alternate candidate ID.
    lyrx::lyrics::LocalCache cache(cacheDir);
    const auto cached = cache.Load(track.artist, track.title, track.durationMs);
    LYRX_CHECK(cached.ok());
    LYRX_CHECK(cached.value().offsetMs == 300);
    LYRX_CHECK(cached.value().activeCandidateId == "local:Test Song.lrc");

    fs::remove_all(tempRoot, ec);
}

} // namespace

int main() {
    TestMetadataSanitizer();
    TestAccentExtractor();
    TestLyricsParser();
    TestScriptScorer();
    TestLocalLoaderCacheAndManager();
    std::cout << "lyrics_media_test passed all assertions.\n";
    return 0;
}
