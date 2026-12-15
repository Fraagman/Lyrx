#include "app/AppController.hpp"

#include "app/AppWindow.hpp"
#include "app/DesktopPinning.hpp"
#include "app/FullscreenDetector.hpp"
#include "app/WindowManager.hpp"
#include "config/BuiltinPresets.hpp"
#include "config/ConfigManager.hpp"
#include "config/PresetShare.hpp"
#include "config/SceneManager.hpp"
#include "core/Logger.hpp"
#include "core/PathManager.hpp"
#include "lyrics/LyricsManager.hpp"
#include "media/SmtcMonitor.hpp"
#include "render/D2DWindowRenderer.hpp"
#include "ui/FlyoutMenu.hpp"
#include "ui/HoverOverlay.hpp"
#include "ui/SettingsWindow.hpp"
#include "ui/UpdateChecker.hpp"
#include "ui/WarpAlignHud.hpp"

#include <windows.h>
#include <shellapi.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <string>

namespace lyrx::app {

namespace {

constexpr const char* kAppVersion = "0.1.0";

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

} // namespace

struct AppController::Impl {
    Impl(UiDispatcher& disp, AppWindow& win)
        : dispatcher(disp),
          window(win),
          mediaMonitor(disp),
          lyricsEngine(disp),
          settingsWindow(kAppVersion, core::PathManager::IsPortableMode()),
          updateChecker(disp) {}

    UiDispatcher& dispatcher;
    AppWindow& window;

    config::ConfigManager configManager;
    config::SceneManager sceneManager;
    media::SmtcMonitor mediaMonitor;
    lyrics::LyricsManager lyricsEngine;
    ui::SettingsWindow settingsWindow;
    ui::FlyoutMenu flyoutMenu;
    ui::HoverOverlay hoverOverlay;
    ui::WarpAlignHud warpHud;
    ui::UpdateChecker updateChecker;
    TrayIcon trayIcon;

    core::AppConfig config{};
    core::MediaTrackInfo currentTrack{};
    core::LyricsDocument currentLyrics{};
    core::PlaybackStatus currentStatus = core::PlaybackStatus::Stopped;
    std::string lastRequestedTrackKey;

    bool hiddenByFullscreen = false;
    bool hiddenByPauseIdle = false;
    bool isPaused = false;
    std::chrono::steady_clock::time_point pausedSince{};
    std::chrono::steady_clock::time_point lastClockLog{};

    std::filesystem::path BoundsStorePath() const {
        return core::PathManager::GetBaseDataDir() / L"window_bounds.json";
    }

    void SaveBoundsForCurrentMonitor() {
        const core::NativeWindowHandle hwnd = window.GetHwnd();
        if (!hwnd) {
            return;
        }
        const std::string key = WindowManager::BuildMonitorResolutionKey(hwnd);
        const core::RectF bounds = WindowManager::GetWindowBounds(hwnd);
        if (bounds.width < 100.0f || bounds.height < 48.0f) {
            return;
        }

        nlohmann::json j = nlohmann::json::object();
        {
            std::ifstream in(BoundsStorePath());
            if (in.is_open()) {
                try {
                    in >> j;
                    if (!j.is_object()) j = nlohmann::json::object();
                } catch (...) {
                    j = nlohmann::json::object();
                }
            }
        }
        j[key] = {
            {"x", bounds.x},
            {"y", bounds.y},
            {"width", bounds.width},
            {"height", bounds.height}
        };

        std::ofstream out(BoundsStorePath(), std::ios::trunc);
        if (out.is_open()) {
            out << j.dump(2);
        }
    }

    bool LoadBoundsForCurrentMonitor(core::RectF& outBounds) const {
        const core::NativeWindowHandle hwnd = window.GetHwnd();
        if (!hwnd) {
            return false;
        }
        const std::string key = WindowManager::BuildMonitorResolutionKey(hwnd);
        std::ifstream in(BoundsStorePath());
        if (!in.is_open()) {
            return false;
        }
        try {
            nlohmann::json j;
            in >> j;
            if (j.is_object() && j.contains(key) && j[key].is_object()) {
                const auto& b = j[key];
                outBounds.x = b.value("x", 0.0f);
                outBounds.y = b.value("y", 0.0f);
                outBounds.width = b.value("width", 0.0f);
                outBounds.height = b.value("height", 0.0f);
                return outBounds.width >= 100.0f && outBounds.height >= 48.0f;
            }
        } catch (...) {
        }
        return false;
    }

    void ApplyOrientationWindowSizeHint(core::LayoutOrientation prevOrient, core::LayoutOrientation nextOrient) {
        const bool wasSpine = (prevOrient == core::LayoutOrientation::SideSpineCW ||
                               prevOrient == core::LayoutOrientation::SideSpineCCW);
        const bool isSpine = (nextOrient == core::LayoutOrientation::SideSpineCW ||
                              nextOrient == core::LayoutOrientation::SideSpineCCW);
        const bool wasPanel = (prevOrient == core::LayoutOrientation::VerticalPanel);
        const bool isPanel = (nextOrient == core::LayoutOrientation::VerticalPanel);

        if (wasSpine == isSpine && wasPanel == isPanel) {
            return;
        }

        const core::NativeWindowHandle hwnd = window.GetHwnd();
        core::RectF b = WindowManager::GetWindowBounds(hwnd);
        const float dpi = window.GetDpiScale();
        if (isSpine) {
            b.width = 140.0f * dpi;
            b.height = 560.0f * dpi;
        } else if (isPanel) {
            b.width = 620.0f * dpi;
            b.height = 240.0f * dpi;
        } else {
            b.width = 680.0f * dpi;
            b.height = 148.0f * dpi;
        }
        WindowManager::ApplyBoundsSafe(hwnd, b);
    }

    void ApplyConfigLive(const core::AppConfig& nextConfig, bool persist) {
        const auto prevOrient = config.visual.orientation;
        const bool prevClickThrough = config.clickThroughLocked;
        const auto prevFilterMode = config.sourceFilterMode;
        const auto prevFilterApps = config.sourceFilterAppIds;
        const bool prevPreferOrig = config.preferOriginalScript;

        config = nextConfig;
        sceneManager.LoadFromConfig(config);

        ApplyOrientationWindowSizeHint(prevOrient, config.visual.orientation);
        window.GetRenderer().SetVisualSettings(config.visual);

        const core::NativeWindowHandle hwnd = window.GetHwnd();
        if (prevClickThrough != config.clickThroughLocked) {
            WindowManager::SetClickThroughLocked(hwnd, config.clickThroughLocked);
            hoverOverlay.SetClickThroughLocked(config.clickThroughLocked);
        }
        hoverOverlay.SetEnabled(config.hoverControlsEnabled);

        DesktopPinning::ApplyZOrder(hwnd, config.zOrderMode);

        if (prevFilterMode != config.sourceFilterMode || prevFilterApps != config.sourceFilterAppIds) {
            mediaMonitor.SetSourceFilter(config.sourceFilterMode, config.sourceFilterAppIds);
        }
        if (prevPreferOrig != config.preferOriginalScript && !currentTrack.title.empty()) {
            lyricsEngine.RequestLyricsAsync(currentTrack, config.preferOriginalScript);
        }

        if (!config.autoHideOnPause) {
            hiddenByPauseIdle = false;
            window.CancelPauseAutoHideTimer();
        } else if (isPaused && !hiddenByPauseIdle && !currentTrack.title.empty()) {
            window.SchedulePauseAutoHideTimer(config.autoHideDelaySec * 1000u);
        }
        if (!config.hideInFullscreen) {
            hiddenByFullscreen = false;
        } else {
            hiddenByFullscreen = FullscreenDetector::IsFullscreenAppActive(hwnd);
        }
        UpdateOverlayVisibility();

        settingsWindow.SyncConfig(config);
        window.GetRenderer().RenderFrame();
        window.UpdateTimerState();

        if (persist) {
            configManager.Save(config);
        }
    }

    void ApplyPreset(core::PresetId preset) {
        core::AppConfig updated = config;
        const core::WarpSettings preservedWarp = updated.visual.warp;
        updated.visual = configManager.GetBuiltinPreset(preset);
        updated.visual.warp = preservedWarp;
        updated.activeSceneId.clear();
        ApplyConfigLive(updated, true);
    }

    void ActivateScene(const std::string& sceneId) {
        auto res = sceneManager.ActivateScene(sceneId);
        if (!res.ok()) {
            return;
        }
        const auto& scene = res.value();
        core::AppConfig updated = config;
        updated.visual = scene.visual;
        sceneManager.SaveToConfig(updated);

        WindowManager::ApplyBoundsSafe(window.GetHwnd(), scene.windowBounds);
        ApplyConfigLive(updated, true);
        SyncHoverOverlayRect();
    }

    void SyncHoverOverlayRect() {
        const core::NativeWindowHandle hwnd = window.GetHwnd();
        if (!hwnd) {
            return;
        }
        hoverOverlay.UpdateAnchorRect(WindowManager::GetWindowBounds(hwnd), window.GetDpiScale());
    }

    void UpdateOverlayVisibility() {
        const bool shouldHide = hiddenByFullscreen || hiddenByPauseIdle;
        window.SetOverlayVisible(!shouldHide);
        if (shouldHide) {
            hoverOverlay.SetMainWindowHovered(false);
        }
    }

    void SetupHoverCallbacks() {
        ui::HoverOverlay::Callbacks cbs;
        cbs.onPrevious = [this]() {
            mediaMonitor.SendTransportCommand(core::TransportCommand::Previous);
        };
        cbs.onPlayPause = [this]() {
            mediaMonitor.SendTransportCommand(core::TransportCommand::PlayPause);
        };
        cbs.onNext = [this]() {
            mediaMonitor.SendTransportCommand(core::TransportCommand::Next);
        };
        cbs.onAdjustOffset = [this](std::int32_t deltaMs) {
            if (currentTrack.trackKey.empty()) {
                return;
            }
            const std::int32_t nextOffset = currentLyrics.offsetMs + deltaMs;
            currentLyrics.offsetMs = nextOffset;
            lyricsEngine.SetTrackOffsetMs(currentTrack.trackKey, nextOffset);
            window.GetRenderer().SetLyricsDocument(currentLyrics);
            window.GetRenderer().RenderFrame();
            hoverOverlay.SetLyricsMeta(currentLyrics.offsetMs, currentLyrics.alternates.size());
        };
        cbs.onCycleAltLyrics = [this]() {
            if (!currentTrack.trackKey.empty()) {
                lyricsEngine.CycleAlternateAsync(currentTrack.trackKey);
            }
        };
        hoverOverlay.Initialize(window.GetHwnd(), std::move(cbs));
        hoverOverlay.SetEnabled(config.hoverControlsEnabled);
        hoverOverlay.SetClickThroughLocked(config.clickThroughLocked);
        SyncHoverOverlayRect();
    }

    void SetupWarpCallbacks() {
        ui::WarpAlignHud::Callbacks cbs;
        cbs.onCommitted = [this](const core::WarpSettings& warp) {
            core::AppConfig updated = config;
            updated.visual.warp = warp;
            settingsWindow.SetWarpAlignActive(false);
            ApplyConfigLive(updated, true);
        };
        cbs.onCancelled = [this]() {
            settingsWindow.SetWarpAlignActive(false);
            window.GetRenderer().SetVisualSettings(config.visual);
            window.GetRenderer().RenderFrame();
        };
        cbs.onChanged = [this]() {
            window.UpdateTimerState();
        };
        warpHud.SetCallbacks(std::move(cbs));
    }

    void SetupSettingsCallbacks() {
        ui::SettingsCallbacks cbs;
        cbs.onConfigChanged = [this](const core::AppConfig& updated) {
            ApplyConfigLive(updated, true);
        };
        cbs.onApplyPreset = [this](core::PresetId preset) {
            ApplyPreset(preset);
        };
        cbs.onSaveCurrentScene = [this](const std::string& name) {
            const core::NativeWindowHandle hwnd = window.GetHwnd();
            const std::string monKey = WindowManager::BuildMonitorResolutionKey(hwnd);
            const core::RectF bounds = WindowManager::GetWindowBounds(hwnd);
            auto res = sceneManager.AddScene(name, monKey, bounds, config.visual);
            if (res.ok()) {
                sceneManager.ActivateScene(res.value().id);
                sceneManager.SaveToConfig(config);
                configManager.Save(config);
                settingsWindow.SyncConfig(config);
            }
        };
        cbs.onActivateScene = [this](const std::string& id) {
            ActivateScene(id);
        };
        cbs.onDeleteScene = [this](const std::string& id) {
            if (sceneManager.DeleteScene(id).ok()) {
                sceneManager.SaveToConfig(config);
                configManager.Save(config);
                settingsWindow.SyncConfig(config);
            }
        };
        cbs.onRenameScene = [this](const std::string& id, const std::string& newName) {
            if (sceneManager.RenameScene(id, newName).ok()) {
                sceneManager.SaveToConfig(config);
                configManager.Save(config);
                settingsWindow.SyncConfig(config);
            }
        };
        cbs.onToggleWarpAlign = [this]() {
            if (warpHud.IsActive()) {
                warpHud.EndEdit(window.GetRenderer(), true);
            } else {
                warpHud.BeginEdit(window.GetRenderer());
                settingsWindow.SetWarpAlignActive(true);
            }
        };
        cbs.onResetWarpFlat = [this]() {
            core::AppConfig updated = config;
            updated.visual.warp = core::WarpSettings{};
            ApplyConfigLive(updated, true);
        };
        cbs.onOpenLocalLyricsFolder = []() {
            core::PathManager::EnsureDirectoriesExist();
            const auto dir = core::PathManager::GetLocalLyricsDir();
            ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        };
        cbs.onExportPresetJson = [this](bool includePosAndWarp) {
            const core::RectF bounds = WindowManager::GetWindowBounds(window.GetHwnd());
            return config::PresetShare::ExportPresetJson(
                config.visual,
                includePosAndWarp,
                includePosAndWarp ? std::optional<core::RectF>(bounds) : std::nullopt);
        };
        cbs.onImportPresetJson = [this](const std::string& json) -> core::Result<void> {
            auto res = config::PresetShare::ImportPresetBundleJson(json);
            if (!res.ok()) {
                return core::Result<void>::Err(res.error().code, res.error().message, res.error().nativeCode);
            }
            core::AppConfig updated = config;
            updated.visual = res.value().visual;
            if (res.value().includesPositionAndWarp && res.value().windowBounds.has_value()) {
                WindowManager::ApplyBoundsSafe(window.GetHwnd(), *res.value().windowBounds);
            }
            ApplyConfigLive(updated, true);
            return core::Result<void>::Ok();
        };
        cbs.onCheckUpdates = [this](std::function<void(core::Result<core::UpdateReleaseInfo>)> cb) {
            updateChecker.CheckForUpdatesAsync(kAppVersion, std::move(cb));
        };
        cbs.onOpenUrl = [](const std::string& url) {
            ui::UpdateChecker::OpenReleasePage(url);
        };
        settingsWindow.SetCallbacks(std::move(cbs));
    }

    void OpenFlyoutAt(int screenX, int screenY) {
        ui::FlyoutMenuState state;
        state.activePreset = config.visual.activePreset;
        state.activeSceneId = config.activeSceneId;
        state.scenes = config.scenes;
        state.warpAlignActive = warpHud.IsActive();
        state.clickThroughLocked = config.clickThroughLocked;
        state.hoverBarEnabled = config.hoverControlsEnabled;

        ui::FlyoutMenuCallbacks cbs;
        cbs.onSelectScene = [this](const std::string& id) {
            ActivateScene(id);
        };
        cbs.onSelectPreset = [this](core::PresetId preset) {
            ApplyPreset(preset);
        };
        cbs.onToggleAlignSurface = [this]() {
            if (warpHud.IsActive()) {
                warpHud.EndEdit(window.GetRenderer(), true);
            } else {
                warpHud.BeginEdit(window.GetRenderer());
                settingsWindow.SetWarpAlignActive(true);
            }
        };
        cbs.onToggleClickThrough = [this]() {
            core::AppConfig updated = config;
            updated.clickThroughLocked = !updated.clickThroughLocked;
            ApplyConfigLive(updated, true);
        };
        cbs.onToggleHoverBar = [this]() {
            core::AppConfig updated = config;
            updated.hoverControlsEnabled = !updated.hoverControlsEnabled;
            ApplyConfigLive(updated, true);
        };
        cbs.onOpenSettings = [this]() {
            settingsWindow.OpenOrFocus(window.GetHwnd(), config);
        };
        cbs.onExit = []() {
            PostQuitMessage(0);
        };

        flyoutMenu.ShowAt(window.GetHwnd(), screenX, screenY, state, std::move(cbs));
    }
};

AppController::AppController(UiDispatcher& dispatcher, AppWindow& window)
    : impl_(std::make_unique<Impl>(dispatcher, window)) {}

AppController::~AppController() {
    Shutdown();
}

void AppController::Initialize() {
    auto cfgRes = impl_->configManager.Load();
    impl_->config = cfgRes.ok() ? std::move(cfgRes.value()) : config::ConfigManager::CreateDefaultConfig();
    impl_->sceneManager.LoadFromConfig(impl_->config);

    // Restore saved position for current monitor/resolution, clamped safely on screen.
    core::RectF savedBounds;
    if (impl_->LoadBoundsForCurrentMonitor(savedBounds)) {
        WindowManager::ApplyBoundsSafe(impl_->window.GetHwnd(), savedBounds);
    } else {
        WindowManager::EnsureOnScreen(impl_->window.GetHwnd());
    }

    impl_->window.GetRenderer().SetVisualSettings(impl_->config.visual);
    impl_->window.GetRenderer().SetIdlePreview(true);
    impl_->window.GetRenderer().RenderFrame();

    WindowManager::SetClickThroughLocked(impl_->window.GetHwnd(), impl_->config.clickThroughLocked);
    DesktopPinning::ApplyZOrder(impl_->window.GetHwnd(), impl_->config.zOrderMode);

    impl_->SetupHoverCallbacks();
    impl_->SetupWarpCallbacks();
    impl_->SetupSettingsCallbacks();

    TrayIcon::Callbacks trayCbs;
    trayCbs.onOpenFlyout = [this](int x, int y) {
        impl_->OpenFlyoutAt(x, y);
    };
    trayCbs.onOpenSettings = [this]() {
        impl_->settingsWindow.OpenOrFocus(impl_->window.GetHwnd(), impl_->config);
    };
    impl_->trayIcon.Initialize(impl_->window.GetHwnd(), std::move(trayCbs));

    impl_->mediaMonitor.SetSourceFilter(impl_->config.sourceFilterMode, impl_->config.sourceFilterAppIds);
    impl_->mediaMonitor.Start(this);
    impl_->lyricsEngine.Start(this);

    // Perform initial fullscreen check once on startup (subsequent checks are WinEvent-driven).
    OnForegroundOrDesktopChanged();
}

void AppController::Shutdown() {
    if (!impl_) {
        return;
    }
    impl_->SaveBoundsForCurrentMonitor();
    impl_->flyoutMenu.Close();
    impl_->settingsWindow.Close();
    impl_->hoverOverlay.Shutdown();
    impl_->trayIcon.Shutdown();
    impl_->lyricsEngine.Stop();
    impl_->mediaMonitor.Stop();
}

void AppController::OnTrackChanged(const core::MediaTrackInfo& track) {
    impl_->currentTrack = track;
    impl_->window.GetRenderer().SetTrackContext(track);

    const bool hasMedia = !track.title.empty() || !track.artist.empty();
    impl_->window.GetRenderer().SetIdlePreview(!hasMedia);
    impl_->hoverOverlay.SetTrackInfo(track, impl_->currentStatus);

    if (!hasMedia) {
        impl_->lastRequestedTrackKey.clear();
        impl_->currentLyrics = core::LyricsDocument{};
        impl_->window.GetRenderer().SetLyricsDocument(impl_->currentLyrics);
        impl_->hoverOverlay.SetLyricsMeta(0, 0);
        impl_->trayIcon.UpdateTooltip(L"Lyrx — Waiting for media");
        impl_->window.GetRenderer().RenderFrame();
        impl_->window.UpdateTimerState();
        return;
    }

    const std::string tipUtf8 = track.artist.empty()
                                    ? ("Lyrx — " + track.title)
                                    : ("Lyrx — " + track.artist + " - " + track.title);
    impl_->trayIcon.UpdateTooltip(Utf8ToWide(tipUtf8));

    if (track.trackKey != impl_->lastRequestedTrackKey) {
        impl_->lastRequestedTrackKey = track.trackKey;
        impl_->currentLyrics = core::LyricsDocument{};
        impl_->window.GetRenderer().SetLyricsDocument(impl_->currentLyrics);
        impl_->lyricsEngine.RequestLyricsAsync(track, impl_->config.preferOriginalScript);
    }

    impl_->window.GetRenderer().RenderFrame();
    impl_->window.UpdateTimerState();
}

void AppController::OnTimelineChanged(const core::TimelineState& timeline) {
    impl_->currentStatus = timeline.status;
    impl_->isPaused = (timeline.status != core::PlaybackStatus::Playing);
    if (impl_->isPaused) {
        if (impl_->pausedSince.time_since_epoch().count() == 0) {
            impl_->pausedSince = std::chrono::steady_clock::now();
        }
        if (impl_->config.autoHideOnPause && !impl_->hiddenByPauseIdle && !impl_->currentTrack.title.empty()) {
            impl_->window.SchedulePauseAutoHideTimer(impl_->config.autoHideDelaySec * 1000u);
        }
    } else {
        impl_->pausedSince = {};
        impl_->hiddenByPauseIdle = false;
        impl_->window.CancelPauseAutoHideTimer();
        impl_->UpdateOverlayVisibility();
    }

    impl_->hoverOverlay.SetTrackInfo(impl_->currentTrack, timeline.status);
    impl_->window.GetRenderer().UpdatePlaybackClock(timeline.positionMs, timeline.status);
    impl_->window.GetRenderer().RenderFrame();
    impl_->window.UpdateTimerState();
}

void AppController::OnLyricsReady(const core::LyricsDocument& document) {
    if (!impl_->currentTrack.trackKey.empty() &&
        !document.trackKey.empty() &&
        document.trackKey != impl_->currentTrack.trackKey) {
        return;
    }
    impl_->currentLyrics = document;
    impl_->window.GetRenderer().SetLyricsDocument(document);
    impl_->hoverOverlay.SetLyricsMeta(document.offsetMs, document.alternates.size());
    impl_->window.GetRenderer().RenderFrame();
    impl_->window.UpdateTimerState();
}

void AppController::OnLyricsStatusChanged(const std::string&, bool, const std::string&) {}

void AppController::OnRenderTick() {
    if (impl_->hiddenByFullscreen || impl_->hiddenByPauseIdle) {
        return;
    }
    const auto state = impl_->mediaMonitor.GetTimelineState();
    impl_->window.GetRenderer().UpdatePlaybackClock(state.positionMs, state.status);

    if (state.status == core::PlaybackStatus::Playing) {
        const auto now = std::chrono::steady_clock::now();
        if (now - impl_->lastClockLog >= std::chrono::milliseconds(1000)) {
            impl_->lastClockLog = now;
            LYRX_LOG_DEBUG("Clock", "{} - {} | {}ms / {}ms",
                           impl_->currentTrack.artist,
                           impl_->currentTrack.title,
                           state.positionMs,
                           state.durationMs);
        }
    }

    impl_->window.GetRenderer().RenderFrame();
    impl_->window.UpdateTimerState();
}

void AppController::OnForegroundOrDesktopChanged() {
    if (impl_->config.hideInFullscreen) {
        const bool fs = FullscreenDetector::IsFullscreenAppActive(impl_->window.GetHwnd());
        if (fs != impl_->hiddenByFullscreen) {
            impl_->hiddenByFullscreen = fs;
            impl_->UpdateOverlayVisibility();
        }
    }

    if (!impl_->hiddenByFullscreen && !impl_->hiddenByPauseIdle) {
        DesktopPinning::EnsureDesktopLayerVisible(impl_->window.GetHwnd(), impl_->config.zOrderMode);
    }
}

void AppController::OnPauseAutoHideTimerFired() {
    if (impl_->config.autoHideOnPause && impl_->isPaused && !impl_->currentTrack.title.empty()) {
        impl_->hiddenByPauseIdle = true;
        impl_->UpdateOverlayVisibility();
    }
}

void AppController::OnWindowMovedOrResized() {
    impl_->SyncHoverOverlayRect();
    impl_->SaveBoundsForCurrentMonitor();
}

void AppController::OnWindowHoverChanged(bool hovered) {
    impl_->hoverOverlay.SetMainWindowHovered(hovered);
}

void AppController::OnOpenContextFlyout(int screenX, int screenY) {
    impl_->OpenFlyoutAt(screenX, screenY);
}

void AppController::OnOpenSettings() {
    impl_->settingsWindow.OpenOrFocus(impl_->window.GetHwnd(), impl_->config);
}

void AppController::OnSystemThemeChanged() {
    impl_->trayIcon.RefreshThemeIcon();
    impl_->hoverOverlay.RefreshTheme();
}

void AppController::OnDisplayChanged() {
    WindowManager::EnsureOnScreen(impl_->window.GetHwnd());
    impl_->SyncHoverOverlayRect();
}

void AppController::OnActivateFromSecondInstance() {
    OnOpenSettings();
}

bool AppController::HandleWarpMouseDown(core::Vec2 dipPoint) {
    return impl_->warpHud.OnMouseDown(impl_->window.GetRenderer(), dipPoint);
}

bool AppController::HandleWarpMouseMove(core::Vec2 dipPoint) {
    return impl_->warpHud.OnMouseMove(impl_->window.GetRenderer(), dipPoint);
}

bool AppController::HandleWarpMouseUp(core::Vec2 dipPoint) {
    return impl_->warpHud.OnMouseUp(impl_->window.GetRenderer(), dipPoint);
}

bool AppController::HandleWarpKeyDown(std::uint32_t virtualKey) {
    return impl_->warpHud.OnKeyDown(impl_->window.GetRenderer(), virtualKey);
}

bool AppController::IsClickThroughLocked() const noexcept {
    return impl_->config.clickThroughLocked;
}

bool AppController::IsWarpAlignActive() const noexcept {
    return impl_->warpHud.IsActive();
}

core::ZOrderMode AppController::GetZOrderMode() const noexcept {
    return impl_->config.zOrderMode;
}

bool AppController::NeedsContinuousRender() const {
    if (impl_->hiddenByFullscreen || impl_->hiddenByPauseIdle) {
        return false;
    }
    return impl_->window.GetRenderer().NeedsContinuousAnimation();
}

std::int64_t AppController::GetNextWakeDelayMs() const {
    if (impl_->hiddenByFullscreen || impl_->hiddenByPauseIdle) {
        return -1;
    }
    return impl_->window.GetRenderer().GetNextWakeDelayMs();
}

bool AppController::HandleTrayMessage(std::uint32_t msg, std::uintptr_t wParam, std::intptr_t lParam) {
    return impl_->trayIcon.HandleMessage(msg, wParam, lParam);
}

} // namespace lyrx::app
