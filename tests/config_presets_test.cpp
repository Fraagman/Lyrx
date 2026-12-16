#include "config/BuiltinPresets.hpp"
#include "config/ConfigManager.hpp"
#include "config/PresetShare.hpp"
#include "config/SceneManager.hpp"
#include "core/PathManager.hpp"

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>

namespace {

void CheckImpl(bool condition, const char* expr, const char* file, int line) {
    if (!condition) {
        std::cerr << "Check failed at " << file << ":" << line << ": " << expr << "\n";
        std::exit(1);
    }
}

#define LYRX_CHECK(expr) CheckImpl(static_cast<bool>(expr), #expr, __FILE__, __LINE__)

bool ApproxEqual(float a, float b, float eps = 1e-4f) {
    return std::fabs(a - b) <= eps;
}

bool ColorEqual(const lyrx::core::ColorRgba& a, const lyrx::core::ColorRgba& b) {
    return ApproxEqual(a.r, b.r) &&
           ApproxEqual(a.g, b.g) &&
           ApproxEqual(a.b, b.b) &&
           ApproxEqual(a.a, b.a);
}

bool RectEqual(const lyrx::core::RectF& a, const lyrx::core::RectF& b) {
    return ApproxEqual(a.x, b.x) &&
           ApproxEqual(a.y, b.y) &&
           ApproxEqual(a.width, b.width) &&
           ApproxEqual(a.height, b.height);
}

bool WarpEqual(const lyrx::core::WarpSettings& a, const lyrx::core::WarpSettings& b) {
    if (a.enabled != b.enabled ||
        !ApproxEqual(a.yawDeg, b.yawDeg) ||
        !ApproxEqual(a.pitchDeg, b.pitchDeg) ||
        !ApproxEqual(a.rollDeg, b.rollDeg) ||
        !ApproxEqual(a.perspectiveDepth, b.perspectiveDepth) ||
        !ApproxEqual(a.surfaceShadowAngleDeg, b.surfaceShadowAngleDeg)) {
        return false;
    }
    for (std::size_t i = 0; i < 4; ++i) {
        if (!ApproxEqual(a.quad[i].x, b.quad[i].x) || !ApproxEqual(a.quad[i].y, b.quad[i].y)) {
            return false;
        }
    }
    return true;
}

void TestBuiltinPresets() {
    using namespace lyrx::config;
    using namespace lyrx::core;

    const auto& descriptors = BuiltinPresets::AllDescriptors();
    LYRX_CHECK(descriptors.size() == 7);

    for (const auto& desc : descriptors) {
        const auto parsed = BuiltinPresets::FromKey(desc.key);
        LYRX_CHECK(parsed.has_value() && *parsed == desc.id);
        const auto parsedName = BuiltinPresets::FromKey(desc.displayName);
        LYRX_CHECK(parsedName.has_value() && *parsedName == desc.id);
        const auto preset = BuiltinPresets::Get(desc.id);
        LYRX_CHECK(preset.activePreset == desc.id);
        LYRX_CHECK(!preset.typography.primaryFontFamily.empty());
        LYRX_CHECK(preset.typography.fontSize > 0.0f);
        LYRX_CHECK(preset.visibleLineCount >= 1);
    }

    const auto ghost = BuiltinPresets::Get(PresetId::Ghost);
    LYRX_CHECK(ghost.card.backdrop == CardBackdropStyle::None);
    LYRX_CHECK(ghost.shadow.enabled);

    const auto focus = BuiltinPresets::Get(PresetId::FocusStack);
    LYRX_CHECK(focus.orientation == LayoutOrientation::VerticalPanel);
    LYRX_CHECK(focus.visibleLineCount == 3 || focus.visibleLineCount == 5);
    LYRX_CHECK(focus.typography.activeColor.a > focus.typography.inactiveColor.a);

    const auto spine = BuiltinPresets::Get(PresetId::SideSpine);
    LYRX_CHECK(spine.orientation == LayoutOrientation::SideSpineCW);

    const auto ticker = BuiltinPresets::Get(PresetId::TaskbarTicker);
    LYRX_CHECK(ticker.orientation == LayoutOrientation::HorizontalBar);
    LYRX_CHECK(ticker.visibleLineCount == 1);

    const auto glass = BuiltinPresets::Get(PresetId::GlassCard);
    LYRX_CHECK(glass.card.backdrop == CardBackdropStyle::Acrylic ||
               glass.card.backdrop == CardBackdropStyle::Mica);
    LYRX_CHECK(glass.card.showHairlineBorder);
    LYRX_CHECK(glass.card.showAlbumArt);

    const auto studio = BuiltinPresets::Get(PresetId::StudioCard);
    LYRX_CHECK(studio.card.backdrop == CardBackdropStyle::MatteDark ||
               studio.card.backdrop == CardBackdropStyle::MatteLight ||
               studio.card.backdrop == CardBackdropStyle::MatteAlbumTinted);
    LYRX_CHECK(studio.card.showAlbumArt);

    const auto editorial = BuiltinPresets::Get(PresetId::Editorial);
    LYRX_CHECK(!editorial.card.showAlbumArt);
    LYRX_CHECK(editorial.card.backdrop == CardBackdropStyle::None);
}

void TestSceneManager() {
    using namespace lyrx::config;
    using namespace lyrx::core;

    SceneManager mgr;
    LYRX_CHECK(mgr.Count() == 0);
    LYRX_CHECK(mgr.GetActiveScene() == nullptr);

    // Invalid inputs rejected cleanly
    LYRX_CHECK(!mgr.AddScene("   ", "MON1", RectF{0, 0, 500, 120}, BuiltinPresets::Get(PresetId::Ghost)).ok());
    LYRX_CHECK(!mgr.AddScene("Bad Bounds", "MON1", RectF{0, 0, 0, 120}, BuiltinPresets::Get(PresetId::Ghost)).ok());

    auto glass = BuiltinPresets::Get(PresetId::GlassCard);
    glass.warp.enabled = true;
    glass.warp.quad = {Vec2{0.05f, 0.02f}, Vec2{0.92f, 0.08f}, Vec2{0.96f, 0.94f}, Vec2{0.03f, 0.90f}};
    glass.warp.yawDeg = 12.5f;

    auto s1 = mgr.AddScene("Desk Wall", "DISPLAY1-2560x1440", RectF{300, 200, 720, 180}, glass);
    LYRX_CHECK(s1.ok());
    LYRX_CHECK(s1.value().id == "desk-wall");

    auto s2 = mgr.CreateSceneFromPreset("Desk Wall", PresetId::Editorial, "DISPLAY2-1920x1080", RectF{50, 80, 420, 260});
    LYRX_CHECK(s2.ok());
    LYRX_CHECK(s2.value().id == "desk-wall-2");

    // Duplicate custom id fails
    LYRX_CHECK(!mgr.AddScene("Another", "DISPLAY1-2560x1440", RectF{10, 10, 400, 100}, glass, "desk-wall").ok());

    LYRX_CHECK(mgr.FindById("desk-wall") != nullptr);
    LYRX_CHECK(mgr.FindByName("Desk Wall") != nullptr);
    LYRX_CHECK(mgr.FindByMonitor("DISPLAY1-2560x1440").size() == 1);

    auto activated = mgr.ActivateScene("desk-wall");
    LYRX_CHECK(activated.ok());
    LYRX_CHECK(mgr.GetActiveScene() != nullptr);
    LYRX_CHECK(mgr.GetActiveScene()->id == "desk-wall");

    LYRX_CHECK(mgr.RenameScene("desk-wall-2", "Side Monitor Editorial").ok());
    LYRX_CHECK(mgr.FindById("desk-wall-2")->name == "Side Monitor Editorial");

    glass.warp.pitchDeg = -8.0f;
    LYRX_CHECK(mgr.UpdateScene("desk-wall", "DISPLAY1-2560x1440", RectF{320, 220, 740, 190}, glass).ok());
    LYRX_CHECK(ApproxEqual(mgr.FindById("desk-wall")->visual.warp.pitchDeg, -8.0f));

    AppConfig cfg;
    mgr.SaveToConfig(cfg);
    LYRX_CHECK(cfg.scenes.size() == 2);
    LYRX_CHECK(cfg.activeSceneId == "desk-wall");

    SceneManager reloaded(cfg);
    LYRX_CHECK(reloaded.Count() == 2);
    LYRX_CHECK(reloaded.GetActiveSceneId() == "desk-wall");

    LYRX_CHECK(reloaded.DeleteScene("desk-wall").ok());
    LYRX_CHECK(reloaded.GetActiveScene() == nullptr);
    LYRX_CHECK(reloaded.Count() == 1);
}

void TestPresetShare() {
    using namespace lyrx::config;
    using namespace lyrx::core;

    VisualSettings settings = BuiltinPresets::Get(PresetId::StudioCard);
    settings.typography.primaryFontFamily = "Cascadia Mono";
    settings.typography.fallbackFontFamily = "Noto Sans Devanagari";
    settings.typography.fontSize = 27.5f;
    settings.typography.highlightColor = {0.9f, 0.35f, 0.55f, 1.0f};
    settings.highlightStyle = HighlightStyle::SoftGlow;
    settings.highlightIntensity = 1.4f;
    settings.warp.enabled = true;
    settings.warp.quad = {Vec2{0.1f, 0.12f}, Vec2{0.88f, 0.05f}, Vec2{0.93f, 0.91f}, Vec2{0.07f, 0.95f}};
    settings.warp.yawDeg = 18.0f;
    settings.warp.pitchDeg = -6.5f;
    settings.warp.rollDeg = 3.25f;
    settings.warp.perspectiveDepth = 1250.0f;
    settings.warp.surfaceShadowAngleDeg = 135.0f;

    const RectF bounds{140.0f, 260.0f, 640.0f, 210.0f};

    // 1. Style-only export must omit warp and windowBounds
    const std::string styleOnlyJson = PresetShare::ExportPresetJson(settings, false, bounds);
    LYRX_CHECK(styleOnlyJson.find("\"warp\"") == std::string::npos);
    LYRX_CHECK(styleOnlyJson.find("\"windowBounds\"") == std::string::npos);

    auto styleBundle = PresetShare::ImportPresetBundleJson(styleOnlyJson);
    LYRX_CHECK(styleBundle.ok());
    LYRX_CHECK(!styleBundle.value().includesPositionAndWarp);
    LYRX_CHECK(!styleBundle.value().windowBounds.has_value());
    LYRX_CHECK(!styleBundle.value().visual.warp.enabled);
    LYRX_CHECK(styleBundle.value().visual.typography.primaryFontFamily == "Cascadia Mono");
    LYRX_CHECK(styleBundle.value().visual.typography.fallbackFontFamily == "Noto Sans Devanagari");
    LYRX_CHECK(ApproxEqual(styleBundle.value().visual.typography.fontSize, 27.5f));
    LYRX_CHECK(ColorEqual(styleBundle.value().visual.typography.highlightColor, settings.typography.highlightColor));
    LYRX_CHECK(styleBundle.value().visual.highlightStyle == HighlightStyle::SoftGlow);
    LYRX_CHECK(ApproxEqual(styleBundle.value().visual.highlightIntensity, 1.4f));

    // 2. Position + 3D Warp export must preserve bounds and all WarpSettings
    const std::string fullJson = PresetShare::ExportPresetJson(settings, true, bounds);
    auto fullBundle = PresetShare::ImportPresetBundleJson(fullJson);
    LYRX_CHECK(fullBundle.ok());
    LYRX_CHECK(fullBundle.value().includesPositionAndWarp);
    LYRX_CHECK(fullBundle.value().windowBounds.has_value());
    LYRX_CHECK(RectEqual(*fullBundle.value().windowBounds, bounds));
    LYRX_CHECK(WarpEqual(fullBundle.value().visual.warp, settings.warp));

    auto directVisual = PresetShare::ImportPresetJson(fullJson);
    LYRX_CHECK(directVisual.ok());
    LYRX_CHECK(WarpEqual(directVisual.value().warp, settings.warp));

    // 3. Malformed / invalid inputs return ParseFailure cleanly
    LYRX_CHECK(!PresetShare::ImportPresetJson("").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson("{not valid json").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson("[]").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson("{}").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson(R"({"format":"other","visual":{}})").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson(R"({"schemaVersion":99,"visual":{}})").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson(R"({"visual":{"orientation":"Diagonal"}})").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson(R"({"visual":{"typography":{"fontSize":"large"}}})").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson(R"({"visual":{"warp":{"quad":[{"x":0,"y":0}]}}})").ok());
    LYRX_CHECK(!PresetShare::ImportPresetJson(R"({"visual":{},"windowBounds":{"x":0,"y":0,"width":-5,"height":100}})").ok());
}

void TestConfigManagerRoundTrip() {
    using namespace lyrx::config;
    using namespace lyrx::core;

    const std::filesystem::path tempDir =
        std::filesystem::temp_directory_path() / "lyrx_config_presets_test";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    const std::filesystem::path configFile = tempDir / "config.json";

    std::unique_ptr<IConfigStore> store = std::make_unique<ConfigManager>(configFile);

    // First launch (no file on disk) returns sensible defaults
    auto firstLoad = store->Load();
    LYRX_CHECK(firstLoad.ok());
    LYRX_CHECK(firstLoad.value().visual.activePreset == PresetId::Ghost);
    LYRX_CHECK(firstLoad.value().visual.gapIndicatorStyle == GapIndicatorStyle::MusicIcon);
    LYRX_CHECK(firstLoad.value().visual.card.albumArtAlignment == AlbumArtAlignment::Left);
    LYRX_CHECK(firstLoad.value().zOrderMode == ZOrderMode::DesktopLayer);
    LYRX_CHECK(firstLoad.value().hoverControlsEnabled);
    LYRX_CHECK(!firstLoad.value().clickThroughLocked);
    LYRX_CHECK(firstLoad.value().preferOriginalScript);
    LYRX_CHECK(!firstLoad.value().preferNativeScriptEvenIfUnsynced);
    LYRX_CHECK(firstLoad.value().autoHideOnPause);
    LYRX_CHECK(firstLoad.value().autoHideDelaySec == 4);
    LYRX_CHECK(firstLoad.value().hideInFullscreen);
    LYRX_CHECK(firstLoad.value().launchAtStartup);
    LYRX_CHECK(!firstLoad.value().hasCompletedFirstRun);
    LYRX_CHECK(firstLoad.value().showIntroText);
    LYRX_CHECK(firstLoad.value().sourceFilterMode == SourceFilterMode::AllPlayers);

    // Populate all AppConfig fields
    AppConfig cfg;
    cfg.visual = store->GetBuiltinPreset(PresetId::GlassCard);
    cfg.visual.transitionMode = TransitionMode::SpringBounce;
    cfg.visual.gapIndicatorStyle = GapIndicatorStyle::MinimalEqualizer;
    cfg.visual.card.albumArtAlignment = AlbumArtAlignment::Right;
    cfg.visual.typography.primaryFontFamily = "Segoe UI Variable";
    cfg.visual.typography.fallbackFontFamily = "Yu Gothic UI";
    cfg.visual.warp.enabled = true;
    cfg.visual.warp.rollDeg = -4.5f;
    cfg.zOrderMode = ZOrderMode::DesktopLayer;
    cfg.hoverControlsEnabled = false;
    cfg.clickThroughLocked = true;
    cfg.preferOriginalScript = false;
    cfg.preferNativeScriptEvenIfUnsynced = true;
    cfg.autoHideOnPause = true;
    cfg.autoHideDelaySec = 42;
    cfg.hideInFullscreen = false;
    cfg.launchAtStartup = false;
    cfg.hasCompletedFirstRun = true;
    cfg.showIntroText = false;
    cfg.sourceFilterMode = SourceFilterMode::AllowOnlyList;
    cfg.sourceFilterAppIds = {"Spotify.exe", "msedge.exe"};

    SceneManager sceneMgr;
    auto scene1 = sceneMgr.AddScene(
        "Living Room",
        "DISPLAY1-3840x2160",
        RectF{400.0f, 300.0f, 900.0f, 240.0f},
        cfg.visual,
        "living-room");
    LYRX_CHECK(scene1.ok());
    LYRX_CHECK(sceneMgr.ActivateScene("living-room").ok());
    sceneMgr.SaveToConfig(cfg);

    LYRX_CHECK(store->Save(cfg).ok());
    LYRX_CHECK(std::filesystem::exists(configFile));

    // Verify no leftover temp files remain
    for (const auto& entry : std::filesystem::directory_iterator(tempDir)) {
        LYRX_CHECK(entry.path().filename() == L"config.json");
    }

    auto loaded = store->Load();
    LYRX_CHECK(loaded.ok());
    const AppConfig& out = loaded.value();

    LYRX_CHECK(out.visual.activePreset == PresetId::GlassCard);
    LYRX_CHECK(out.visual.transitionMode == TransitionMode::SpringBounce);
    LYRX_CHECK(out.visual.gapIndicatorStyle == GapIndicatorStyle::MinimalEqualizer);
    LYRX_CHECK(out.visual.card.albumArtAlignment == AlbumArtAlignment::Right);
    LYRX_CHECK(out.visual.typography.fallbackFontFamily == "Yu Gothic UI");
    LYRX_CHECK(WarpEqual(out.visual.warp, cfg.visual.warp));
    LYRX_CHECK(out.zOrderMode == ZOrderMode::DesktopLayer);
    LYRX_CHECK(out.hoverControlsEnabled == false);
    LYRX_CHECK(out.clickThroughLocked == true);
    LYRX_CHECK(out.preferOriginalScript == false);
    LYRX_CHECK(out.preferNativeScriptEvenIfUnsynced == true);
    LYRX_CHECK(out.autoHideOnPause == true);
    LYRX_CHECK(out.autoHideDelaySec == 42);
    LYRX_CHECK(out.hideInFullscreen == false);
    LYRX_CHECK(out.launchAtStartup == false);
    LYRX_CHECK(out.hasCompletedFirstRun == true);
    LYRX_CHECK(out.showIntroText == false);
    LYRX_CHECK(out.sourceFilterMode == SourceFilterMode::AllowOnlyList);
    LYRX_CHECK(out.sourceFilterAppIds.size() == 2);
    LYRX_CHECK(out.sourceFilterAppIds[0] == "Spotify.exe");
    LYRX_CHECK(out.sourceFilterAppIds[1] == "msedge.exe");
    LYRX_CHECK(out.activeSceneId == "living-room");
    LYRX_CHECK(out.scenes.size() == 1);
    LYRX_CHECK(out.scenes[0].id == "living-room");
    LYRX_CHECK(out.scenes[0].name == "Living Room");
    LYRX_CHECK(out.scenes[0].monitorKey == "DISPLAY1-3840x2160");
    LYRX_CHECK(RectEqual(out.scenes[0].windowBounds, cfg.scenes[0].windowBounds));
    LYRX_CHECK(WarpEqual(out.scenes[0].visual.warp, cfg.scenes[0].visual.warp));

    // Save a second time (atomic overwrite)
    cfg.autoHideDelaySec = 7;
    LYRX_CHECK(store->Save(cfg).ok());
    auto reloaded = store->Load();
    LYRX_CHECK(reloaded.ok());
    LYRX_CHECK(reloaded.value().autoHideDelaySec == 7);

    // Corrupt file returns ParseFailure cleanly
    {
        std::ofstream corrupt(configFile, std::ios::trunc | std::ios::binary);
        corrupt << "{ corrupt json";
    }
    auto badLoad = store->Load();
    LYRX_CHECK(!badLoad.ok());
    LYRX_CHECK(badLoad.error().code == ErrorCode::ParseFailure);

    // Default ConfigManager resolves PathManager::GetConfigPath()
    ConfigManager defaultMgr;
    LYRX_CHECK(defaultMgr.GetConfigPath() == PathManager::GetConfigPath());

    std::filesystem::remove_all(tempDir, ec);
}

} // namespace

int main() {
    TestBuiltinPresets();
    TestSceneManager();
    TestPresetShare();
    TestConfigManagerRoundTrip();
    std::cout << "config_presets_test passed.\n";
    return 0;
}
