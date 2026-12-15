#include "app/FullscreenDetector.hpp"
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

    std::cout << "milestone5_audit_test passed.\n";
    return 0;
}
