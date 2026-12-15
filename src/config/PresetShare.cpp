#include "config/PresetShare.hpp"

#include <nlohmann/json.hpp>

#include "config/JsonDetail.inl"

#include <format>

namespace lyrx::config {

namespace {

constexpr std::string_view kPresetFormatTag = "lyrx-preset";

} // namespace

std::string PresetShare::ExportPresetJson(
    const core::VisualSettings& settings,
    bool includePositionAndWarp,
    const std::optional<core::RectF>& bounds) {
    nlohmann::json root{
        {"format", kPresetFormatTag},
        {"schemaVersion", kPresetSchemaVersion},
        {"includesPositionAndWarp", includePositionAndWarp},
        {"visual", detail::VisualSettingsToJson(settings, includePositionAndWarp)}
    };

    if (includePositionAndWarp && bounds.has_value()) {
        root["windowBounds"] = detail::RectToJson(*bounds);
    }

    return root.dump(2);
}

core::Result<ImportedPreset> PresetShare::ImportPresetBundleJson(std::string_view json) {
    if (json.empty()) {
        return core::Result<ImportedPreset>::Err(
            core::ErrorCode::ParseFailure,
            "Preset JSON cannot be empty");
    }

    nlohmann::json root = nlohmann::json::parse(json.begin(), json.end(), nullptr, false);
    if (root.is_discarded()) {
        return core::Result<ImportedPreset>::Err(
            core::ErrorCode::ParseFailure,
            "Malformed preset JSON syntax");
    }
    if (!root.is_object()) {
        return core::Result<ImportedPreset>::Err(
            core::ErrorCode::ParseFailure,
            "Preset JSON root must be an object");
    }

    if (root.contains("format")) {
        const auto& fmt = root.at("format");
        if (!fmt.is_string() || fmt.get<std::string>() != kPresetFormatTag) {
            return core::Result<ImportedPreset>::Err(
                core::ErrorCode::ParseFailure,
                "Unsupported preset format identifier");
        }
    }

    if (root.contains("schemaVersion")) {
        const auto& ver = root.at("schemaVersion");
        if (!ver.is_number_integer()) {
            return core::Result<ImportedPreset>::Err(
                core::ErrorCode::ParseFailure,
                "Field 'schemaVersion' must be an integer");
        }
        const int version = ver.get<int>();
        if (version < 1 || version > kPresetSchemaVersion) {
            return core::Result<ImportedPreset>::Err(
                core::ErrorCode::ParseFailure,
                std::format("Unsupported preset schemaVersion {}", version));
        }
    }

    if (!root.contains("visual") || !root.at("visual").is_object()) {
        return core::Result<ImportedPreset>::Err(
            core::ErrorCode::ParseFailure,
            "Preset JSON must contain a 'visual' object");
    }

    bool includesPosAndWarp = false;
    if (auto r = detail::ReadOptionalBool(root, "includesPositionAndWarp", "root", includesPosAndWarp); !r) {
        return core::Result<ImportedPreset>::Err(r.error().code, r.error().message);
    }

    auto visualRes = detail::JsonToVisualSettings(root.at("visual"), "visual");
    if (!visualRes) {
        return core::Result<ImportedPreset>::Err(visualRes.error().code, visualRes.error().message);
    }

    ImportedPreset bundle;
    bundle.visual = std::move(visualRes.value());
    bundle.includesPositionAndWarp = includesPosAndWarp || root.at("visual").contains("warp") || root.contains("windowBounds");

    if (root.contains("windowBounds")) {
        auto boundsRes = detail::JsonToRect(root.at("windowBounds"), "windowBounds");
        if (!boundsRes) {
            return core::Result<ImportedPreset>::Err(boundsRes.error().code, boundsRes.error().message);
        }
        bundle.windowBounds = boundsRes.value();
    }

    if (!includesPosAndWarp && !root.at("visual").contains("warp")) {
        bundle.visual.warp = core::WarpSettings{};
    }

    return core::Result<ImportedPreset>::Ok(std::move(bundle));
}

core::Result<core::VisualSettings> PresetShare::ImportPresetJson(std::string_view json) {
    auto bundle = ImportPresetBundleJson(json);
    if (!bundle) {
        return core::Result<core::VisualSettings>::Err(bundle.error().code, bundle.error().message);
    }
    return core::Result<core::VisualSettings>::Ok(std::move(bundle.value().visual));
}

} // namespace lyrx::config
