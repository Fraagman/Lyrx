// Internal JSON serialization/validation helpers.
// Included ONLY by .cpp files in src/config/ after <nlohmann/json.hpp>.
#pragma once

#include "config/BuiltinPresets.hpp"
#include "core/Result.hpp"
#include "core/Types.hpp"

#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace lyrx::config::detail {

using Json = nlohmann::json;

template <typename EnumT, std::size_t N>
inline std::string_view EnumToString(
    EnumT value,
    const std::array<std::pair<EnumT, std::string_view>, N>& table) noexcept {
    for (const auto& [k, v] : table) {
        if (k == value) {
            return v;
        }
    }
    return table[0].second;
}

template <typename EnumT, std::size_t N>
inline std::optional<EnumT> StringToEnum(
    std::string_view str,
    const std::array<std::pair<EnumT, std::string_view>, N>& table) noexcept {
    for (const auto& [k, v] : table) {
        if (v == str) {
            return k;
        }
    }
    return std::nullopt;
}

inline constexpr std::array<std::pair<core::PresetId, std::string_view>, 7> kPresetMap{{
    {core::PresetId::Ghost, "Ghost"},
    {core::PresetId::FocusStack, "FocusStack"},
    {core::PresetId::SideSpine, "SideSpine"},
    {core::PresetId::TaskbarTicker, "TaskbarTicker"},
    {core::PresetId::GlassCard, "GlassCard"},
    {core::PresetId::StudioCard, "StudioCard"},
    {core::PresetId::Editorial, "Editorial"}
}};

inline constexpr std::array<std::pair<core::LayoutOrientation, std::string_view>, 4> kOrientationMap{{
    {core::LayoutOrientation::HorizontalBar, "HorizontalBar"},
    {core::LayoutOrientation::VerticalPanel, "VerticalPanel"},
    {core::LayoutOrientation::SideSpineCW, "SideSpineCW"},
    {core::LayoutOrientation::SideSpineCCW, "SideSpineCCW"}
}};

inline constexpr std::array<std::pair<core::SyncGranularity, std::string_view>, 2> kSyncGranularityMap{{
    {core::SyncGranularity::WordByWord, "WordByWord"},
    {core::SyncGranularity::LineByLine, "LineByLine"}
}};

inline constexpr std::array<std::pair<core::HighlightStyle, std::string_view>, 3> kHighlightStyleMap{{
    {core::HighlightStyle::ColorSweep, "ColorSweep"},
    {core::HighlightStyle::SoftGlow, "SoftGlow"},
    {core::HighlightStyle::SubtleWordPop, "SubtleWordPop"}
}};

inline constexpr std::array<std::pair<core::TransitionMode, std::string_view>, 7> kTransitionModeMap{{
    {core::TransitionMode::Instant, "Instant"},
    {core::TransitionMode::Crossfade, "Crossfade"},
    {core::TransitionMode::VerticalSlide, "VerticalSlide"},
    {core::TransitionMode::BlurFade, "BlurFade"},
    {core::TransitionMode::ScalePop, "ScalePop"},
    {core::TransitionMode::HorizontalWipe, "HorizontalWipe"},
    {core::TransitionMode::SpringBounce, "SpringBounce"}
}};

inline constexpr std::array<std::pair<core::GapIndicatorStyle, std::string_view>, 5> kGapIndicatorMap{{
    {core::GapIndicatorStyle::MusicIcon, "MusicIcon"},
    {core::GapIndicatorStyle::BreathingDots, "BreathingDots"},
    {core::GapIndicatorStyle::MinimalEqualizer, "MinimalEqualizer"},
    {core::GapIndicatorStyle::TrackInfo, "TrackInfo"},
    {core::GapIndicatorStyle::Hidden, "Hidden"}
}};

inline constexpr std::array<std::pair<core::AlbumArtAlignment, std::string_view>, 4> kAlbumArtAlignmentMap{{
    {core::AlbumArtAlignment::Left, "Left"},
    {core::AlbumArtAlignment::Right, "Right"},
    {core::AlbumArtAlignment::Top, "Top"},
    {core::AlbumArtAlignment::Bottom, "Bottom"}
}};

inline constexpr std::array<std::pair<core::TextAlign, std::string_view>, 3> kTextAlignMap{{
    {core::TextAlign::Left, "Left"},
    {core::TextAlign::Center, "Center"},
    {core::TextAlign::Right, "Right"}
}};

inline constexpr std::array<std::pair<core::CardBackdropStyle, std::string_view>, 6> kCardBackdropMap{{
    {core::CardBackdropStyle::None, "None"},
    {core::CardBackdropStyle::Acrylic, "Acrylic"},
    {core::CardBackdropStyle::Mica, "Mica"},
    {core::CardBackdropStyle::MatteDark, "MatteDark"},
    {core::CardBackdropStyle::MatteLight, "MatteLight"},
    {core::CardBackdropStyle::MatteAlbumTinted, "MatteAlbumTinted"}
}};

inline constexpr std::array<std::pair<core::ZOrderMode, std::string_view>, 3> kZOrderMap{{
    {core::ZOrderMode::DesktopLayer, "DesktopLayer"},
    {core::ZOrderMode::AlwaysOnTop, "AlwaysOnTop"},
    {core::ZOrderMode::Normal, "Normal"}
}};

inline constexpr std::array<std::pair<core::SourceFilterMode, std::string_view>, 3> kSourceFilterMap{{
    {core::SourceFilterMode::AllPlayers, "AllPlayers"},
    {core::SourceFilterMode::IgnoreList, "IgnoreList"},
    {core::SourceFilterMode::AllowOnlyList, "AllowOnlyList"}
}};

inline core::Result<float> ReadFloat(
    const Json& obj,
    const char* key,
    std::string_view path,
    float minVal,
    float maxVal) {
    if (!obj.contains(key)) {
        return core::Result<float>::Err(core::ErrorCode::ParseFailure, std::format("Missing field '{}.{}'", path, key));
    }
    const auto& v = obj.at(key);
    if (!v.is_number()) {
        return core::Result<float>::Err(core::ErrorCode::ParseFailure, std::format("Field '{}.{}' must be a number", path, key));
    }
    const double d = v.get<double>();
    if (!std::isfinite(d)) {
        return core::Result<float>::Err(core::ErrorCode::ParseFailure, std::format("Field '{}.{}' must be finite", path, key));
    }
    const float f = static_cast<float>(d);
    if (f < minVal || f > maxVal) {
        return core::Result<float>::Err(
            core::ErrorCode::ParseFailure,
            std::format("Field '{}.{}' out of range [{}, {}]", path, key, minVal, maxVal));
    }
    return core::Result<float>::Ok(f);
}

inline core::Result<void> ReadOptionalFloat(
    const Json& obj,
    const char* key,
    std::string_view path,
    float minVal,
    float maxVal,
    float& out) {
    if (!obj.contains(key)) {
        return core::Result<void>::Ok();
    }
    auto res = ReadFloat(obj, key, path, minVal, maxVal);
    if (!res) {
        return core::Result<void>::Err(res.error().code, res.error().message);
    }
    out = res.value();
    return core::Result<void>::Ok();
}

inline core::Result<void> ReadOptionalBool(
    const Json& obj,
    const char* key,
    std::string_view path,
    bool& out) {
    if (!obj.contains(key)) {
        return core::Result<void>::Ok();
    }
    const auto& v = obj.at(key);
    if (!v.is_boolean()) {
        return core::Result<void>::Err(core::ErrorCode::ParseFailure, std::format("Field '{}.{}' must be a boolean", path, key));
    }
    out = v.get<bool>();
    return core::Result<void>::Ok();
}

inline core::Result<void> ReadOptionalString(
    const Json& obj,
    const char* key,
    std::string_view path,
    std::string& out) {
    if (!obj.contains(key)) {
        return core::Result<void>::Ok();
    }
    const auto& v = obj.at(key);
    if (!v.is_string()) {
        return core::Result<void>::Err(core::ErrorCode::ParseFailure, std::format("Field '{}.{}' must be a string", path, key));
    }
    out = v.get<std::string>();
    return core::Result<void>::Ok();
}

template <typename EnumT, std::size_t N>
inline core::Result<void> ReadOptionalEnum(
    const Json& obj,
    const char* key,
    std::string_view path,
    const std::array<std::pair<EnumT, std::string_view>, N>& table,
    EnumT& out) {
    if (!obj.contains(key)) {
        return core::Result<void>::Ok();
    }
    const auto& v = obj.at(key);
    if (!v.is_string()) {
        return core::Result<void>::Err(core::ErrorCode::ParseFailure, std::format("Field '{}.{}' must be a string", path, key));
    }
    const std::string str = v.get<std::string>();
    const auto parsed = StringToEnum(str, table);
    if (!parsed.has_value()) {
        return core::Result<void>::Err(
            core::ErrorCode::ParseFailure,
            std::format("Invalid value '{}' for '{}.{}'", str, path, key));
    }
    out = *parsed;
    return core::Result<void>::Ok();
}

inline Json ColorToJson(const core::ColorRgba& c) {
    return Json{{"r", c.r}, {"g", c.g}, {"b", c.b}, {"a", c.a}};
}

inline core::Result<core::ColorRgba> JsonToColor(const Json& obj, std::string_view path) {
    if (!obj.is_object()) {
        return core::Result<core::ColorRgba>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", path));
    }
    core::ColorRgba c;
    auto r = ReadFloat(obj, "r", path, 0.0f, 1.0f);
    if (!r) return core::Result<core::ColorRgba>::Err(r.error().code, r.error().message);
    auto g = ReadFloat(obj, "g", path, 0.0f, 1.0f);
    if (!g) return core::Result<core::ColorRgba>::Err(g.error().code, g.error().message);
    auto b = ReadFloat(obj, "b", path, 0.0f, 1.0f);
    if (!b) return core::Result<core::ColorRgba>::Err(b.error().code, b.error().message);
    auto a = ReadFloat(obj, "a", path, 0.0f, 1.0f);
    if (!a) return core::Result<core::ColorRgba>::Err(a.error().code, a.error().message);
    c.r = r.value();
    c.g = g.value();
    c.b = b.value();
    c.a = a.value();
    return core::Result<core::ColorRgba>::Ok(c);
}

inline Json RectToJson(const core::RectF& rect) {
    return Json{{"x", rect.x}, {"y", rect.y}, {"width", rect.width}, {"height", rect.height}};
}

inline core::Result<core::RectF> JsonToRect(const Json& obj, std::string_view path) {
    if (!obj.is_object()) {
        return core::Result<core::RectF>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", path));
    }
    constexpr float kMaxCoord = 100000.0f;
    auto x = ReadFloat(obj, "x", path, -kMaxCoord, kMaxCoord);
    if (!x) return core::Result<core::RectF>::Err(x.error().code, x.error().message);
    auto y = ReadFloat(obj, "y", path, -kMaxCoord, kMaxCoord);
    if (!y) return core::Result<core::RectF>::Err(y.error().code, y.error().message);
    auto w = ReadFloat(obj, "width", path, 1.0f, kMaxCoord);
    if (!w) return core::Result<core::RectF>::Err(w.error().code, w.error().message);
    auto h = ReadFloat(obj, "height", path, 1.0f, kMaxCoord);
    if (!h) return core::Result<core::RectF>::Err(h.error().code, h.error().message);
    return core::Result<core::RectF>::Ok(core::RectF{x.value(), y.value(), w.value(), h.value()});
}

inline Json WarpToJson(const core::WarpSettings& w) {
    Json quadArr = Json::array();
    for (const auto& pt : w.quad) {
        quadArr.push_back(Json{{"x", pt.x}, {"y", pt.y}});
    }
    return Json{
        {"enabled", w.enabled},
        {"quad", std::move(quadArr)},
        {"yawDeg", w.yawDeg},
        {"pitchDeg", w.pitchDeg},
        {"rollDeg", w.rollDeg},
        {"perspectiveDepth", w.perspectiveDepth},
        {"surfaceShadowAngleDeg", w.surfaceShadowAngleDeg}
    };
}

inline core::Result<core::WarpSettings> JsonToWarp(const Json& obj, std::string_view path) {
    if (!obj.is_object()) {
        return core::Result<core::WarpSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", path));
    }
    core::WarpSettings w;
    if (auto r = ReadOptionalBool(obj, "enabled", path, w.enabled); !r) {
        return core::Result<core::WarpSettings>::Err(r.error().code, r.error().message);
    }
    if (obj.contains("quad")) {
        const auto& q = obj.at("quad");
        if (!q.is_array() || q.size() != 4) {
            return core::Result<core::WarpSettings>::Err(
                core::ErrorCode::ParseFailure,
                std::format("'{}.quad' must be an array of 4 points", path));
        }
        for (std::size_t i = 0; i < 4; ++i) {
            const auto ptPath = std::format("{}.quad[{}]", path, i);
            if (!q[i].is_object()) {
                return core::Result<core::WarpSettings>::Err(
                    core::ErrorCode::ParseFailure,
                    std::format("'{}' must be an object", ptPath));
            }
            auto px = ReadFloat(q[i], "x", ptPath, -10.0f, 10.0f);
            if (!px) return core::Result<core::WarpSettings>::Err(px.error().code, px.error().message);
            auto py = ReadFloat(q[i], "y", ptPath, -10.0f, 10.0f);
            if (!py) return core::Result<core::WarpSettings>::Err(py.error().code, py.error().message);
            w.quad[i] = core::Vec2{px.value(), py.value()};
        }
    }
    if (auto r = ReadOptionalFloat(obj, "yawDeg", path, -180.0f, 180.0f, w.yawDeg); !r) {
        return core::Result<core::WarpSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalFloat(obj, "pitchDeg", path, -180.0f, 180.0f, w.pitchDeg); !r) {
        return core::Result<core::WarpSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalFloat(obj, "rollDeg", path, -180.0f, 180.0f, w.rollDeg); !r) {
        return core::Result<core::WarpSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalFloat(obj, "perspectiveDepth", path, 50.0f, 20000.0f, w.perspectiveDepth); !r) {
        return core::Result<core::WarpSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalFloat(obj, "surfaceShadowAngleDeg", path, -360.0f, 360.0f, w.surfaceShadowAngleDeg); !r) {
        return core::Result<core::WarpSettings>::Err(r.error().code, r.error().message);
    }
    return core::Result<core::WarpSettings>::Ok(w);
}

inline Json VisualSettingsToJson(const core::VisualSettings& v, bool includeWarp) {
    Json j{
        {"activePreset", EnumToString(v.activePreset, kPresetMap)},
        {"orientation", EnumToString(v.orientation, kOrientationMap)},
        {"visibleLineCount", v.visibleLineCount},
        {"syncGranularity", EnumToString(v.syncGranularity, kSyncGranularityMap)},
        {"highlightStyle", EnumToString(v.highlightStyle, kHighlightStyleMap)},
        {"highlightIntensity", v.highlightIntensity},
        {"transitionMode", EnumToString(v.transitionMode, kTransitionModeMap)},
        {"gapIndicatorStyle", EnumToString(v.gapIndicatorStyle, kGapIndicatorMap)},
        {"typography", {
            {"primaryFontFamily", v.typography.primaryFontFamily},
            {"fallbackFontFamily", v.typography.fallbackFontFamily},
            {"fontSize", v.typography.fontSize},
            {"fontWeight", v.typography.fontWeight},
            {"alignment", EnumToString(v.typography.alignment, kTextAlignMap)},
            {"lineSpacingMultiplier", v.typography.lineSpacingMultiplier},
            {"letterSpacing", v.typography.letterSpacing},
            {"activeColor", ColorToJson(v.typography.activeColor)},
            {"inactiveColor", ColorToJson(v.typography.inactiveColor)},
            {"highlightColor", ColorToJson(v.typography.highlightColor)},
            {"useAlbumAccentTint", v.typography.useAlbumAccentTint}
        }},
        {"shadow", {
            {"enabled", v.shadow.enabled},
            {"angleDeg", v.shadow.angleDeg},
            {"offsetPx", v.shadow.offsetPx},
            {"blurRadius", v.shadow.blurRadius},
            {"opacity", v.shadow.opacity}
        }},
        {"card", {
            {"backdrop", EnumToString(v.card.backdrop, kCardBackdropMap)},
            {"cornerRadius", v.card.cornerRadius},
            {"backgroundOpacity", v.card.backgroundOpacity},
            {"showHairlineBorder", v.card.showHairlineBorder},
            {"showAlbumArt", v.card.showAlbumArt},
            {"albumArtAlignment", EnumToString(v.card.albumArtAlignment, kAlbumArtAlignmentMap)},
            {"paddingPx", v.card.paddingPx}
        }}
    };
    if (includeWarp) {
        j["warp"] = WarpToJson(v.warp);
    }
    return j;
}

inline core::Result<core::VisualSettings> JsonToVisualSettings(const Json& obj, std::string_view path) {
    if (!obj.is_object()) {
        return core::Result<core::VisualSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", path));
    }

    core::PresetId initialPreset = core::PresetId::Ghost;
    if (auto r = ReadOptionalEnum(obj, "activePreset", path, kPresetMap, initialPreset); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }
    core::VisualSettings v = obj.contains("activePreset")
        ? BuiltinPresets::Get(initialPreset)
        : core::VisualSettings{};
    v.activePreset = initialPreset;

    if (auto r = ReadOptionalEnum(obj, "orientation", path, kOrientationMap, v.orientation); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }
    if (obj.contains("visibleLineCount")) {
        const auto& lc = obj.at("visibleLineCount");
        if (!lc.is_number_integer()) {
            return core::Result<core::VisualSettings>::Err(
                core::ErrorCode::ParseFailure,
                std::format("'{}.visibleLineCount' must be an integer", path));
        }
        const auto val = lc.get<std::int64_t>();
        if (val < 1 || val > 20) {
            return core::Result<core::VisualSettings>::Err(
                core::ErrorCode::ParseFailure,
                std::format("'{}.visibleLineCount' must be between 1 and 20", path));
        }
        v.visibleLineCount = static_cast<std::uint8_t>(val);
    }
    if (auto r = ReadOptionalEnum(obj, "syncGranularity", path, kSyncGranularityMap, v.syncGranularity); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalEnum(obj, "highlightStyle", path, kHighlightStyleMap, v.highlightStyle); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalFloat(obj, "highlightIntensity", path, 0.0f, 3.0f, v.highlightIntensity); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalEnum(obj, "transitionMode", path, kTransitionModeMap, v.transitionMode); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }
    if (auto r = ReadOptionalEnum(obj, "gapIndicatorStyle", path, kGapIndicatorMap, v.gapIndicatorStyle); !r) {
        return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
    }

    if (obj.contains("typography")) {
        const auto& t = obj.at("typography");
        const auto tPath = std::format("{}.typography", path);
        if (!t.is_object()) {
            return core::Result<core::VisualSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", tPath));
        }
        if (auto r = ReadOptionalString(t, "primaryFontFamily", tPath, v.typography.primaryFontFamily); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalString(t, "fallbackFontFamily", tPath, v.typography.fallbackFontFamily); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(t, "fontSize", tPath, 6.0f, 256.0f, v.typography.fontSize); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (t.contains("fontWeight")) {
            const auto& fw = t.at("fontWeight");
            if (!fw.is_number_integer()) {
                return core::Result<core::VisualSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}.fontWeight' must be an integer", tPath));
            }
            const auto weight = fw.get<std::int64_t>();
            if (weight < 100 || weight > 1000) {
                return core::Result<core::VisualSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}.fontWeight' must be in [100, 1000]", tPath));
            }
            v.typography.fontWeight = static_cast<std::uint16_t>(weight);
        }
        if (auto r = ReadOptionalEnum(t, "alignment", tPath, kTextAlignMap, v.typography.alignment); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(t, "lineSpacingMultiplier", tPath, 0.5f, 4.0f, v.typography.lineSpacingMultiplier); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(t, "letterSpacing", tPath, -10.0f, 50.0f, v.typography.letterSpacing); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (t.contains("activeColor")) {
            auto c = JsonToColor(t.at("activeColor"), std::format("{}.activeColor", tPath));
            if (!c) return core::Result<core::VisualSettings>::Err(c.error().code, c.error().message);
            v.typography.activeColor = c.value();
        }
        if (t.contains("inactiveColor")) {
            auto c = JsonToColor(t.at("inactiveColor"), std::format("{}.inactiveColor", tPath));
            if (!c) return core::Result<core::VisualSettings>::Err(c.error().code, c.error().message);
            v.typography.inactiveColor = c.value();
        }
        if (t.contains("highlightColor")) {
            auto c = JsonToColor(t.at("highlightColor"), std::format("{}.highlightColor", tPath));
            if (!c) return core::Result<core::VisualSettings>::Err(c.error().code, c.error().message);
            v.typography.highlightColor = c.value();
        }
        if (auto r = ReadOptionalBool(t, "useAlbumAccentTint", tPath, v.typography.useAlbumAccentTint); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
    }

    if (obj.contains("shadow")) {
        const auto& s = obj.at("shadow");
        const auto sPath = std::format("{}.shadow", path);
        if (!s.is_object()) {
            return core::Result<core::VisualSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", sPath));
        }
        if (auto r = ReadOptionalBool(s, "enabled", sPath, v.shadow.enabled); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(s, "angleDeg", sPath, -360.0f, 360.0f, v.shadow.angleDeg); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(s, "offsetPx", sPath, 0.0f, 100.0f, v.shadow.offsetPx); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(s, "blurRadius", sPath, 0.0f, 100.0f, v.shadow.blurRadius); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(s, "opacity", sPath, 0.0f, 1.0f, v.shadow.opacity); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
    }

    if (obj.contains("card")) {
        const auto& c = obj.at("card");
        const auto cPath = std::format("{}.card", path);
        if (!c.is_object()) {
            return core::Result<core::VisualSettings>::Err(core::ErrorCode::ParseFailure, std::format("'{}' must be an object", cPath));
        }
        if (auto r = ReadOptionalEnum(c, "backdrop", cPath, kCardBackdropMap, v.card.backdrop); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(c, "cornerRadius", cPath, 0.0f, 200.0f, v.card.cornerRadius); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(c, "backgroundOpacity", cPath, 0.0f, 1.0f, v.card.backgroundOpacity); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalBool(c, "showHairlineBorder", cPath, v.card.showHairlineBorder); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalBool(c, "showAlbumArt", cPath, v.card.showAlbumArt); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalEnum(c, "albumArtAlignment", cPath, kAlbumArtAlignmentMap, v.card.albumArtAlignment); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
        if (auto r = ReadOptionalFloat(c, "paddingPx", cPath, 0.0f, 200.0f, v.card.paddingPx); !r) {
            return core::Result<core::VisualSettings>::Err(r.error().code, r.error().message);
        }
    }

    if (obj.contains("warp")) {
        auto w = JsonToWarp(obj.at("warp"), std::format("{}.warp", path));
        if (!w) {
            return core::Result<core::VisualSettings>::Err(w.error().code, w.error().message);
        }
        v.warp = w.value();
    }

    return core::Result<core::VisualSettings>::Ok(std::move(v));
}

} // namespace lyrx::config::detail
