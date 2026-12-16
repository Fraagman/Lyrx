#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace lyrx::core {

// Opaque handle representation so src/core never includes <windows.h> or defines HWND.
using NativeWindowHandle = std::uintptr_t;

struct Vec2 {
    float x = 0.0f;
    float y = 0.0f;
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct ColorRgba {
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    float a = 1.0f;
};

// Top-Left, Top-Right, Bottom-Right, Bottom-Left corners for 3D surface warp.
using Quad2D = std::array<Vec2, 4>;

// --- Media Subsystem DTOs ---

enum class PlaybackStatus : std::uint8_t {
    Stopped = 0,
    Playing,
    Paused
};

enum class TransportCommand : std::uint8_t {
    PlayPause = 0,
    Next,
    Previous
};

enum class SourceFilterMode : std::uint8_t {
    AllPlayers = 0,
    IgnoreList,
    AllowOnlyList
};

// Cross-module decoded pixel buffer (BGRA8 premultiplied/straight) avoiding WIC/D2D header coupling.
struct ImageBuffer {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::vector<std::uint8_t> bgraPixels;
    std::uint64_t generationId = 0;
};

struct MediaTrackInfo {
    std::string trackKey;
    std::string title;
    std::string artist;
    std::string album;
    std::string rawTitle;
    std::string rawArtist;
    std::string sourceAppId;
    std::int64_t durationMs = 0;
    bool hasAccentColor = false;
    ColorRgba accentColor{};
    std::optional<ImageBuffer> thumbnail;
};

struct TimelineState {
    std::int64_t positionMs = 0;
    std::int64_t durationMs = 0;
    PlaybackStatus status = PlaybackStatus::Stopped;
    double playbackRate = 1.0;
    std::int64_t anchorQpcTicks = 0;
    std::int64_t qpcFrequency = 0;
};

// --- Lyrics Subsystem DTOs ---

enum class LyricsSyncKind : std::uint8_t {
    None = 0,
    Plain,
    LineSynced,
    WordSynced
};

enum class ScriptType : std::uint8_t {
    Unknown = 0,
    Latin,
    Devanagari,
    Cjk,
    Hangul,
    Arabic,
    Cyrillic,
    Tamil,
    Bengali,
    Gurmukhi,
    Mixed
};

struct LyricWord {
    std::string text;
    std::int64_t startMs = 0;
    std::int64_t endMs = 0;
};

struct LyricLine {
    std::string text;
    std::int64_t startMs = 0;
    std::int64_t endMs = 0;
    std::vector<LyricWord> words;
    bool isInstrumental = false;
    bool hasStanzaBreakBefore = false;
};

struct LyricsCandidateInfo {
    std::string id;
    std::string label;
    std::string source;
    LyricsSyncKind syncKind = LyricsSyncKind::None;
    ScriptType script = ScriptType::Unknown;
    std::int64_t durationMs = 0;
};

struct LyricsDocument {
    std::string trackKey;
    LyricsSyncKind syncKind = LyricsSyncKind::None;
    bool isEstimatedScroll = false;
    std::int32_t offsetMs = 0;
    std::int64_t durationMs = 0;
    float scrollSpeedMultiplier = 1.0f;
    std::string activeCandidateId;
    std::vector<LyricLine> lines;
    std::vector<LyricsCandidateInfo> alternates;
};

// --- Render & Config Subsystem DTOs ---

enum class PresetId : std::uint8_t {
    Ghost = 0,
    FocusStack,
    SideSpine,
    TaskbarTicker,
    GlassCard,
    StudioCard,
    Editorial
};

enum class HighlightStyle : std::uint8_t {
    ColorSweep = 0,
    SoftGlow,
    SubtleWordPop
};

enum class SyncGranularity : std::uint8_t {
    WordByWord = 0,
    LineByLine
};

enum class TransitionMode : std::uint8_t {
    Instant = 0,
    Crossfade,
    VerticalSlide,
    BlurFade,
    ScalePop,
    HorizontalWipe,
    SpringBounce
};

enum class GapIndicatorStyle : std::uint8_t {
    MusicIcon = 0,
    BreathingDots,
    MinimalEqualizer,
    TrackInfo,
    Hidden
};

enum class AlbumArtAlignment : std::uint8_t {
    Left = 0,
    Right,
    Top,
    Bottom
};

enum class LayoutOrientation : std::uint8_t {
    HorizontalBar = 0,
    VerticalPanel,
    SideSpineCW,
    SideSpineCCW
};

enum class TextAlign : std::uint8_t {
    Left = 0,
    Center,
    Right
};

enum class ZOrderMode : std::uint8_t {
    DesktopLayer = 0,
    AlwaysOnTop,
    Normal
};

enum class CardBackdropStyle : std::uint8_t {
    None = 0,
    Acrylic,
    Mica,
    MatteDark,
    MatteLight,
    MatteAlbumTinted
};

struct TypographySettings {
    std::string primaryFontFamily = "Segoe UI Variable";
    std::string fallbackFontFamily;
    float fontSize = 28.0f;
    std::uint16_t fontWeight = 600;
    TextAlign alignment = TextAlign::Center;
    float lineSpacingMultiplier = 1.25f;
    float letterSpacing = 0.0f;
    ColorRgba activeColor{1.0f, 1.0f, 1.0f, 1.0f};
    ColorRgba inactiveColor{1.0f, 1.0f, 1.0f, 0.52f};
    ColorRgba highlightColor{0.45f, 0.80f, 1.0f, 1.0f};
    bool useAlbumAccentTint = false;
};

struct ShadowSettings {
    bool enabled = true;
    float angleDeg = 90.0f;
    float offsetPx = 2.0f;
    float blurRadius = 8.0f;
    float opacity = 0.65f;
};

struct CardSettings {
    CardBackdropStyle backdrop = CardBackdropStyle::None;
    float cornerRadius = 14.0f;
    float backgroundOpacity = 0.72f;
    bool showHairlineBorder = true;
    bool showAlbumArt = false;
    AlbumArtAlignment albumArtAlignment = AlbumArtAlignment::Left;
    float paddingPx = 16.0f;
};

struct WarpSettings {
    bool enabled = false;
    Quad2D quad{
        Vec2{0.0f, 0.0f},
        Vec2{1.0f, 0.0f},
        Vec2{1.0f, 1.0f},
        Vec2{0.0f, 1.0f}
    };
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f;
    float rollDeg = 0.0f;
    float perspectiveDepth = 1000.0f;
    float surfaceShadowAngleDeg = 90.0f;
};

struct VisualSettings {
    PresetId activePreset = PresetId::Ghost;
    LayoutOrientation orientation = LayoutOrientation::HorizontalBar;
    std::uint8_t visibleLineCount = 2;
    SyncGranularity syncGranularity = SyncGranularity::WordByWord;
    HighlightStyle highlightStyle = HighlightStyle::ColorSweep;
    float highlightIntensity = 1.0f;
    TransitionMode transitionMode = TransitionMode::VerticalSlide;
    GapIndicatorStyle gapIndicatorStyle = GapIndicatorStyle::MusicIcon;
    TypographySettings typography;
    ShadowSettings shadow;
    CardSettings card;
    WarpSettings warp;
};

struct SceneProfile {
    std::string id;
    std::string name;
    std::string monitorKey;
    RectF windowBounds{100.0f, 100.0f, 680.0f, 160.0f};
    VisualSettings visual;
};

struct AppConfig {
    VisualSettings visual;
    ZOrderMode zOrderMode = ZOrderMode::DesktopLayer;
    bool hoverControlsEnabled = true;
    bool clickThroughLocked = false;
    bool preferOriginalScript = true;
    bool preferNativeScriptEvenIfUnsynced = false;
    bool autoHideOnPause = true;
    std::uint32_t autoHideDelaySec = 4;
    bool hideInFullscreen = true;
    bool launchAtStartup = true;
    bool hasCompletedFirstRun = false;
    bool showIntroText = true;
    SourceFilterMode sourceFilterMode = SourceFilterMode::AllPlayers;
    std::vector<std::string> sourceFilterAppIds;
    std::string activeSceneId;
    std::vector<SceneProfile> scenes;
};

// --- Update DTO ---

struct UpdateReleaseInfo {
    bool updateAvailable = false;
    std::string latestVersion;
    std::string releaseNotes;
    std::string releaseUrl;
};

} // namespace lyrx::core
