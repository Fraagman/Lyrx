#include "app/AppController.hpp"
#include "app/FullscreenDetector.hpp"
#include "app/StartupManager.hpp"
#include "app/WindowManager.hpp"
#include "core/PathManager.hpp"
#include "core/Types.hpp"
#include "render/AnimationEngine.hpp"

#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

#define LYRX_CHECK(cond)                                                              \
    do {                                                                              \
        if (!(cond)) {                                                                \
            std::cerr << "CHECK FAILED: " #cond " at " << __FILE__ << ":" << __LINE__ \
                      << "\n";                                                        \
            std::abort();                                                             \
        }                                                                             \
    } while (false)

int main() {
    // 1. Zero background polling when paused/idle + one-shot wakeup for line-synced lyrics.
    {
        lyrx::render::AnimationEngine anim;
        lyrx::core::VisualSettings vs;
        vs.transitionMode = lyrx::core::TransitionMode::Instant;
        vs.syncGranularity = lyrx::core::SyncGranularity::LineByLine;
        anim.SetVisualSettings(vs);

        lyrx::core::LyricsDocument doc;
        doc.trackKey = "test::track";
        doc.syncKind = lyrx::core::LyricsSyncKind::LineSynced;
        doc.lines.push_back({"First line", 1000, 5000, {}, false});
        doc.lines.push_back({"Second line", 5000, 9000, {}, false});
        anim.SetLyricsDocument(doc);
        anim.SetTrackDurationMs(120000);

        anim.UpdatePlaybackClock(2000, lyrx::core::PlaybackStatus::Paused);
        anim.AdvanceFrame();
        LYRX_CHECK(!anim.NeedsContinuousAnimation());
        LYRX_CHECK(anim.GetNextWakeDelayMs() == -1);

        anim.UpdatePlaybackClock(2000, lyrx::core::PlaybackStatus::Stopped);
        anim.AdvanceFrame();
        LYRX_CHECK(!anim.NeedsContinuousAnimation());
        LYRX_CHECK(anim.GetNextWakeDelayMs() == -1);

        // Playing line-synced lyrics mid-line should NOT require 60fps animation,
        // and should return exact one-shot delay to next line (5000 - 2000 = 3000ms).
        anim.UpdatePlaybackClock(2000, lyrx::core::PlaybackStatus::Playing);
        anim.AdvanceFrame();
        LYRX_CHECK(!anim.NeedsContinuousAnimation());
        LYRX_CHECK(anim.GetNextWakeDelayMs() == 3000);
    }

    // 2. Portable mode flag switching.
    {
        const auto tempBase = std::filesystem::temp_directory_path() / "lyrx_m5_portable_test";
        std::error_code ec;
        std::filesystem::remove_all(tempBase, ec);

        const auto exeDir = tempBase / "bin";
        const auto appDataRoot = tempBase / "roaming";
        std::filesystem::create_directories(exeDir, ec);
        std::filesystem::create_directories(appDataRoot, ec);

        bool isPortable = true;
        const auto installedDir = lyrx::core::PathManager::ResolveBaseDataDir(exeDir, appDataRoot, isPortable);
        LYRX_CHECK(!isPortable);
        LYRX_CHECK(installedDir == (appDataRoot / L"Lyrx"));

        {
            std::ofstream marker(exeDir / L"portable");
            marker << "";
        }
        const auto portableDir = lyrx::core::PathManager::ResolveBaseDataDir(exeDir, appDataRoot, isPortable);
        LYRX_CHECK(isPortable);
        LYRX_CHECK(portableDir == (exeDir / L"data"));

        std::filesystem::remove_all(tempBase, ec);
    }

    // 3. Multi-monitor coordinate clamping.
    {
        const lyrx::core::RectF work{0.0f, 0.0f, 1920.0f, 1040.0f};

        const auto leftStranded = lyrx::app::WindowManager::ClampBoundsToWorkArea({-5000.0f, 200.0f, 680.0f, 148.0f}, work);
        LYRX_CHECK(leftStranded.x == 0.0f);
        LYRX_CHECK(leftStranded.y == 200.0f);

        const auto rightStranded = lyrx::app::WindowManager::ClampBoundsToWorkArea({8000.0f, 4000.0f, 680.0f, 148.0f}, work);
        LYRX_CHECK(rightStranded.x == 1920.0f - 680.0f);
        LYRX_CHECK(rightStranded.y == 1040.0f - 148.0f);

        const auto oversized = lyrx::app::WindowManager::ClampBoundsToWorkArea({100.0f, 100.0f, 4000.0f, 3000.0f}, work);
        LYRX_CHECK(oversized.width == 1920.0f);
        LYRX_CHECK(oversized.height == 1040.0f);
    }

    // 4. FullscreenDetector coverage logic (deterministic rect check + live call sanity).
    {
        const lyrx::core::RectF mon1{0.0f, 0.0f, 1920.0f, 1080.0f};
        const lyrx::core::RectF mon2{1920.0f, 0.0f, 2560.0f, 1440.0f};
        LYRX_CHECK(!lyrx::app::FullscreenDetector::IsRectCoveringMonitor({100.0f, 100.0f, 1280.0f, 720.0f}, mon1));
        LYRX_CHECK(lyrx::app::FullscreenDetector::IsRectCoveringMonitor({0.0f, 0.0f, 1920.0f, 1080.0f}, mon1));
        LYRX_CHECK(lyrx::app::FullscreenDetector::IsRectCoveringMonitor({1920.0f, 0.0f, 2560.0f, 1440.0f}, mon2));

        HWND shellWnd = GetShellWindow();
        (void)lyrx::app::FullscreenDetector::IsFullscreenAppActive(
            reinterpret_cast<lyrx::core::NativeWindowHandle>(shellWnd));
    }

    // 5. Plain-text estimated scroll LRCLIB duration fallback, wakefulness, and Live Re-Anchor.
    {
        lyrx::render::AnimationEngine anim;
        lyrx::core::VisualSettings vs;
        vs.transitionMode = lyrx::core::TransitionMode::SpringBounce;
        anim.SetVisualSettings(vs);

        lyrx::core::LyricsDocument plainDoc;
        plainDoc.trackKey = "hindi::tum_hi_ho";
        plainDoc.syncKind = lyrx::core::LyricsSyncKind::Plain;
        plainDoc.isEstimatedScroll = true;
        plainDoc.durationMs = 100000; // Fallback when SMTC trackDurationMs == 0
        plainDoc.lines.push_back({"First line", 10000, 35000, {}, false});
        plainDoc.lines.push_back({"Second line with longer words", 35000, 70000, {}, false});
        plainDoc.lines.push_back({"Third line", 70000, 92000, {}, false});
        anim.SetLyricsDocument(plainDoc);
        anim.SetTrackDurationMs(0); // Simulates SMTC missing EndTime

        anim.UpdatePlaybackClock(40000, lyrx::core::PlaybackStatus::Playing);
        anim.AdvanceFrame();
        const auto snap = anim.GetFrameState();
        LYRX_CHECK(snap.estimatedScrollProgress > 0.0f && snap.estimatedScrollProgress < 1.0f);
        LYRX_CHECK(anim.NeedsContinuousAnimation()); // Render loop must stay awake while playing plain text

        anim.ReAnchorPlainAtLine(2, 40000);
        LYRX_CHECK(anim.GetCurrentPlainLineIndex() == 2);
        anim.AdvanceFrame();
        const auto anchored = anim.GetFrameState();
        LYRX_CHECK(anchored.estimatedScrollProgress >= 0.60f);

        anim.UpdatePlaybackClock(40000, lyrx::core::PlaybackStatus::Paused);
        anim.AdvanceFrame();
        LYRX_CHECK(!anim.NeedsContinuousAnimation());
    }

    // 6. First-run intro auto-disable transition + manual restore preservation + StartupManager command format.
    {
        lyrx::core::AppConfig cfg;
        LYRX_CHECK(!cfg.hasCompletedFirstRun);
        LYRX_CHECK(cfg.showIntroText);
        LYRX_CHECK(lyrx::app::AppController::EvaluateFirstRunIntroTransition(cfg));
        LYRX_CHECK(cfg.hasCompletedFirstRun);
        LYRX_CHECK(!cfg.showIntroText);

        // If user manually re-enables showIntroText in Settings, subsequent sessions keep it.
        cfg.showIntroText = true;
        LYRX_CHECK(!lyrx::app::AppController::EvaluateFirstRunIntroTransition(cfg));
        LYRX_CHECK(cfg.showIntroText);

        const std::wstring cmd = lyrx::app::StartupManager::BuildQuotedExeCommand(L"C:\\Program Files\\Lyrx\\Lyrx.exe");
        LYRX_CHECK(cmd == L"\"C:\\Program Files\\Lyrx\\Lyrx.exe\"");
    }

    std::cout << "milestone5_audit_test passed.\n";
    return 0;
}
