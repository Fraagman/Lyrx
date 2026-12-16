#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::core {

// Marshals callbacks from background worker threads onto the Win32 UI thread.
class IAppDispatcher {
public:
    virtual ~IAppDispatcher() = default;
    virtual bool PostUiTask(std::function<void()> task) = 0;
};

// --- Media Interfaces ---

class IMediaObserver {
public:
    virtual ~IMediaObserver() = default;
    virtual void OnTrackChanged(const MediaTrackInfo& track) = 0;
    virtual void OnTimelineChanged(const TimelineState& timeline) = 0;
};

class IMediaMonitor {
public:
    virtual ~IMediaMonitor() = default;
    virtual Result<void> Start(IMediaObserver* observer) = 0;
    virtual void Stop() = 0;
    virtual void SetSourceFilter(SourceFilterMode mode, std::vector<std::string> appIds) = 0;
    virtual void SendTransportCommand(TransportCommand command) = 0;
    [[nodiscard]] virtual std::int64_t GetInterpolatedPositionMs() const = 0;
    [[nodiscard]] virtual TimelineState GetTimelineState() const = 0;
    [[nodiscard]] virtual std::optional<MediaTrackInfo> GetCurrentTrack() const = 0;
};

// --- Lyrics Interfaces ---

class ILyricsObserver {
public:
    virtual ~ILyricsObserver() = default;
    virtual void OnLyricsReady(const LyricsDocument& document) = 0;
    virtual void OnLyricsStatusChanged(const std::string& trackKey, bool loading, const std::string& statusTag) = 0;
};

class ILyricsEngine {
public:
    virtual ~ILyricsEngine() = default;
    virtual Result<void> Start(ILyricsObserver* observer) = 0;
    virtual void Stop() = 0;
    virtual void RequestLyricsAsync(
        const MediaTrackInfo& track,
        bool preferOriginalScript,
        bool preferNativeEvenIfUnsynced = false) = 0;
    virtual void CycleAlternateAsync(const std::string& trackKey) = 0;
    virtual void SetTrackOffsetMs(const std::string& trackKey, std::int32_t offsetMs) = 0;
    virtual void SetTrackScrollSpeed(const std::string& trackKey, float speedMultiplier) = 0;
    virtual void SaveTapSyncedLrcAsync(
        const std::string& trackKey,
        std::vector<LyricLine> stampedLines) = 0;
};

// --- Render Interfaces ---

class IRenderer {
public:
    virtual ~IRenderer() = default;
    virtual Result<void> Initialize(NativeWindowHandle hwnd, std::uint32_t width, std::uint32_t height, float dpiScale) = 0;
    virtual void Shutdown() = 0;
    virtual Result<void> Resize(std::uint32_t width, std::uint32_t height, float dpiScale) = 0;
    virtual void SetVisualSettings(const VisualSettings& settings) = 0;
    virtual void SetTrackContext(const MediaTrackInfo& track) = 0;
    virtual void SetLyricsDocument(const LyricsDocument& document) = 0;
    virtual void UpdatePlaybackClock(std::int64_t positionMs, PlaybackStatus status) = 0;
    virtual void SetIdlePreview(bool active) = 0;
    virtual void SetWarpEditMode(bool active) = 0;
    [[nodiscard]] virtual int HitTestWarpCorner(Vec2 point) const = 0;
    virtual void DragWarpCorner(int cornerIndex, Vec2 point) = 0;
    virtual Result<void> RenderFrame() = 0;
    [[nodiscard]] virtual bool NeedsContinuousAnimation() const = 0;
};

// --- Config Interfaces ---

class IConfigStore {
public:
    virtual ~IConfigStore() = default;
    virtual Result<AppConfig> Load() = 0;
    virtual Result<void> Save(const AppConfig& config) = 0;
    [[nodiscard]] virtual VisualSettings GetBuiltinPreset(PresetId preset) const = 0;
    [[nodiscard]] virtual std::string ExportPresetJson(
        const VisualSettings& settings,
        bool includePositionAndWarp,
        const std::optional<RectF>& bounds) const = 0;
    virtual Result<VisualSettings> ImportPresetJson(std::string_view json) const = 0;
};

// --- UI / Update Interfaces ---

class ISettingsWindow {
public:
    virtual ~ISettingsWindow() = default;
    virtual void OpenOrFocus(NativeWindowHandle parentHwnd, const AppConfig& currentConfig) = 0;
    virtual void Close() = 0;
    [[nodiscard]] virtual bool IsOpen() const = 0;
};

class IUpdateChecker {
public:
    virtual ~IUpdateChecker() = default;
    virtual void CheckForUpdatesAsync(
        std::string_view currentVersion,
        std::function<void(Result<UpdateReleaseInfo>)> callback) = 0;
};

} // namespace lyrx::core
