#include "config/ConfigManager.hpp"

#include "config/BuiltinPresets.hpp"
#include "config/PresetShare.hpp"
#include "core/Logger.hpp"
#include "core/PathManager.hpp"

#include <windows.h>
#include <nlohmann/json.hpp>

#include "config/JsonDetail.inl"

#include <format>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <utility>

namespace lyrx::config {

namespace {

constexpr std::string_view kLogCategory = "Config";

nlohmann::json SceneToJson(const core::SceneProfile& scene) {
    return nlohmann::json{
        {"id", scene.id},
        {"name", scene.name},
        {"monitorKey", scene.monitorKey},
        {"windowBounds", detail::RectToJson(scene.windowBounds)},
        {"visual", detail::VisualSettingsToJson(scene.visual, true)}
    };
}

core::Result<core::SceneProfile> JsonToScene(const nlohmann::json& obj, std::string_view path) {
    if (!obj.is_object()) {
        return core::Result<core::SceneProfile>::Err(
            core::ErrorCode::ParseFailure,
            std::format("'{}' must be an object", path));
    }

    core::SceneProfile scene;
    if (auto r = detail::ReadOptionalString(obj, "id", path, scene.id); !r) {
        return core::Result<core::SceneProfile>::Err(r.error().code, r.error().message);
    }
    if (scene.id.empty()) {
        return core::Result<core::SceneProfile>::Err(
            core::ErrorCode::ParseFailure,
            std::format("'{}.id' must be a non-empty string", path));
    }

    if (auto r = detail::ReadOptionalString(obj, "name", path, scene.name); !r) {
        return core::Result<core::SceneProfile>::Err(r.error().code, r.error().message);
    }
    if (scene.name.empty()) {
        return core::Result<core::SceneProfile>::Err(
            core::ErrorCode::ParseFailure,
            std::format("'{}.name' must be a non-empty string", path));
    }

    if (auto r = detail::ReadOptionalString(obj, "monitorKey", path, scene.monitorKey); !r) {
        return core::Result<core::SceneProfile>::Err(r.error().code, r.error().message);
    }

    if (obj.contains("windowBounds")) {
        auto bounds = detail::JsonToRect(obj.at("windowBounds"), std::format("{}.windowBounds", path));
        if (!bounds) {
            return core::Result<core::SceneProfile>::Err(bounds.error().code, bounds.error().message);
        }
        scene.windowBounds = bounds.value();
    }

    if (obj.contains("visual")) {
        auto vis = detail::JsonToVisualSettings(obj.at("visual"), std::format("{}.visual", path));
        if (!vis) {
            return core::Result<core::SceneProfile>::Err(vis.error().code, vis.error().message);
        }
        scene.visual = std::move(vis.value());
    }

    return core::Result<core::SceneProfile>::Ok(std::move(scene));
}

nlohmann::json AppConfigToJson(const core::AppConfig& config) {
    nlohmann::json scenesArr = nlohmann::json::array();
    for (const auto& scene : config.scenes) {
        scenesArr.push_back(SceneToJson(scene));
    }

    return nlohmann::json{
        {"schemaVersion", ConfigManager::kConfigSchemaVersion},
        {"visual", detail::VisualSettingsToJson(config.visual, true)},
        {"zOrderMode", detail::EnumToString(config.zOrderMode, detail::kZOrderMap)},
        {"hoverControlsEnabled", config.hoverControlsEnabled},
        {"clickThroughLocked", config.clickThroughLocked},
        {"preferOriginalScript", config.preferOriginalScript},
        {"preferNativeScriptEvenIfUnsynced", config.preferNativeScriptEvenIfUnsynced},
        {"autoHideOnPause", config.autoHideOnPause},
        {"autoHideDelaySec", config.autoHideDelaySec},
        {"hideInFullscreen", config.hideInFullscreen},
        {"launchAtStartup", config.launchAtStartup},
        {"hasCompletedFirstRun", config.hasCompletedFirstRun},
        {"showIntroText", config.showIntroText},
        {"sourceFilterMode", detail::EnumToString(config.sourceFilterMode, detail::kSourceFilterMap)},
        {"sourceFilterAppIds", config.sourceFilterAppIds},
        {"activeSceneId", config.activeSceneId},
        {"scenes", std::move(scenesArr)}
    };
}

core::Result<core::AppConfig> JsonToAppConfig(const nlohmann::json& root) {
    if (!root.is_object()) {
        return core::Result<core::AppConfig>::Err(
            core::ErrorCode::ParseFailure,
            "Config JSON root must be an object");
    }

    if (root.contains("schemaVersion")) {
        const auto& ver = root.at("schemaVersion");
        if (!ver.is_number_integer()) {
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::ParseFailure,
                "Field 'schemaVersion' must be an integer");
        }
        const int version = ver.get<int>();
        if (version < 1 || version > ConfigManager::kConfigSchemaVersion) {
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::ParseFailure,
                std::format("Unsupported config schemaVersion {}", version));
        }
    }

    core::AppConfig config = ConfigManager::CreateDefaultConfig();

    if (root.contains("visual")) {
        auto vis = detail::JsonToVisualSettings(root.at("visual"), "visual");
        if (!vis) {
            return core::Result<core::AppConfig>::Err(vis.error().code, vis.error().message);
        }
        config.visual = std::move(vis.value());
    }

    if (auto r = detail::ReadOptionalEnum(root, "zOrderMode", "root", detail::kZOrderMap, config.zOrderMode); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "hoverControlsEnabled", "root", config.hoverControlsEnabled); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "clickThroughLocked", "root", config.clickThroughLocked); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "preferOriginalScript", "root", config.preferOriginalScript); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "preferNativeScriptEvenIfUnsynced", "root", config.preferNativeScriptEvenIfUnsynced); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "autoHideOnPause", "root", config.autoHideOnPause); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (root.contains("autoHideDelaySec")) {
        const auto& d = root.at("autoHideDelaySec");
        if (!d.is_number_integer()) {
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::ParseFailure,
                "Field 'root.autoHideDelaySec' must be an integer");
        }
        const auto delay = d.get<std::int64_t>();
        if (delay < 0 || delay > static_cast<std::int64_t>(std::numeric_limits<std::uint32_t>::max())) {
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::ParseFailure,
                "Field 'root.autoHideDelaySec' out of range");
        }
        config.autoHideDelaySec = static_cast<std::uint32_t>(delay);
    }
    if (auto r = detail::ReadOptionalBool(root, "hideInFullscreen", "root", config.hideInFullscreen); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "launchAtStartup", "root", config.launchAtStartup); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "hasCompletedFirstRun", "root", config.hasCompletedFirstRun); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalBool(root, "showIntroText", "root", config.showIntroText); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }
    if (auto r = detail::ReadOptionalEnum(root, "sourceFilterMode", "root", detail::kSourceFilterMap, config.sourceFilterMode); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }

    if (root.contains("sourceFilterAppIds")) {
        const auto& arr = root.at("sourceFilterAppIds");
        if (!arr.is_array()) {
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::ParseFailure,
                "Field 'root.sourceFilterAppIds' must be an array");
        }
        config.sourceFilterAppIds.clear();
        config.sourceFilterAppIds.reserve(arr.size());
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_string()) {
                return core::Result<core::AppConfig>::Err(
                    core::ErrorCode::ParseFailure,
                    std::format("Field 'root.sourceFilterAppIds[{}]' must be a string", i));
            }
            config.sourceFilterAppIds.push_back(arr[i].get<std::string>());
        }
    }

    if (auto r = detail::ReadOptionalString(root, "activeSceneId", "root", config.activeSceneId); !r) {
        return core::Result<core::AppConfig>::Err(r.error().code, r.error().message);
    }

    if (root.contains("scenes")) {
        const auto& arr = root.at("scenes");
        if (!arr.is_array()) {
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::ParseFailure,
                "Field 'root.scenes' must be an array");
        }
        config.scenes.clear();
        config.scenes.reserve(arr.size());
        for (std::size_t i = 0; i < arr.size(); ++i) {
            auto scene = JsonToScene(arr[i], std::format("scenes[{}]", i));
            if (!scene) {
                return core::Result<core::AppConfig>::Err(scene.error().code, scene.error().message);
            }
            config.scenes.push_back(std::move(scene.value()));
        }
    }

    return core::Result<core::AppConfig>::Ok(std::move(config));
}

} // namespace

ConfigManager::ConfigManager()
    : configPath_(core::PathManager::GetConfigPath()) {}

ConfigManager::ConfigManager(std::filesystem::path configPath)
    : configPath_(std::move(configPath)) {}

const std::filesystem::path& ConfigManager::GetConfigPath() const noexcept {
    return configPath_;
}

core::AppConfig ConfigManager::CreateDefaultConfig() {
    core::AppConfig config;
    config.visual = BuiltinPresets::Get(core::PresetId::Ghost);
    config.zOrderMode = core::ZOrderMode::DesktopLayer;
    config.hoverControlsEnabled = true;
    config.clickThroughLocked = false;
    config.preferOriginalScript = true;
    config.preferNativeScriptEvenIfUnsynced = false;
    config.autoHideOnPause = true;
    config.autoHideDelaySec = 4;
    config.hideInFullscreen = true;
    config.launchAtStartup = true;
    config.hasCompletedFirstRun = false;
    config.showIntroText = true;
    config.sourceFilterMode = core::SourceFilterMode::AllPlayers;
    return config;
}

core::Result<core::AppConfig> ConfigManager::Load() {
    if (configPath_.empty()) {
        return core::Result<core::AppConfig>::Err(
            core::ErrorCode::InvalidArgument,
            "Config file path is empty");
    }

    std::error_code ec;
    if (!std::filesystem::exists(configPath_, ec)) {
        if (ec) {
            LYRX_LOG_WARN(kLogCategory, "Failed to check config path existence: {}", ec.message());
            return core::Result<core::AppConfig>::Err(
                core::ErrorCode::IoFailure,
                std::format("Failed to inspect config path: {}", ec.message()),
                ec.value());
        }
        LYRX_LOG_INFO(kLogCategory, "No existing config found; using first-launch defaults.");
        return core::Result<core::AppConfig>::Ok(CreateDefaultConfig());
    }

    std::ifstream in(configPath_, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return core::Result<core::AppConfig>::Err(
            core::ErrorCode::IoFailure,
            "Failed to open config file for reading");
    }

    std::ostringstream buffer;
    buffer << in.rdbuf();
    if (in.bad()) {
        return core::Result<core::AppConfig>::Err(
            core::ErrorCode::IoFailure,
            "Failed while reading config file");
    }

    const std::string raw = buffer.str();
    if (raw.empty()) {
        return core::Result<core::AppConfig>::Err(
            core::ErrorCode::ParseFailure,
            "Config file is empty");
    }

    nlohmann::json root = nlohmann::json::parse(raw.begin(), raw.end(), nullptr, false);
    if (root.is_discarded()) {
        LYRX_LOG_ERROR(kLogCategory, "Malformed JSON in config file.");
        return core::Result<core::AppConfig>::Err(
            core::ErrorCode::ParseFailure,
            "Malformed JSON in config file");
    }

    auto parsed = JsonToAppConfig(root);
    if (!parsed) {
        LYRX_LOG_ERROR(kLogCategory, "Config validation failed: {}", parsed.error().message);
    }
    return parsed;
}

core::Result<void> ConfigManager::Save(const core::AppConfig& config) {
    if (configPath_.empty()) {
        return core::Result<void>::Err(
            core::ErrorCode::InvalidArgument,
            "Config file path is empty");
    }

    const std::filesystem::path parentDir = configPath_.parent_path();
    if (!parentDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(parentDir, ec);
        if (ec) {
            LYRX_LOG_ERROR(kLogCategory, "Failed to create config directory: {}", ec.message());
            return core::Result<void>::Err(
                core::ErrorCode::IoFailure,
                std::format("Failed to create config directory: {}", ec.message()),
                ec.value());
        }
    }

    const std::string payload = AppConfigToJson(config).dump(2);
    const std::filesystem::path tempPath = std::filesystem::path(
        configPath_.wstring() + L".tmp." + std::to_wstring(GetCurrentProcessId()));

    {
        std::ofstream out(tempPath, std::ios::out | std::ios::trunc | std::ios::binary);
        if (!out.is_open()) {
            return core::Result<void>::Err(
                core::ErrorCode::IoFailure,
                "Failed to create temporary config file");
        }
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::error_code cleanupEc;
            std::filesystem::remove(tempPath, cleanupEc);
            return core::Result<void>::Err(
                core::ErrorCode::IoFailure,
                "Failed while writing temporary config file");
        }
    }

    if (MoveFileExW(
            tempPath.c_str(),
            configPath_.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == FALSE) {
        const DWORD lastError = GetLastError();
        std::error_code cleanupEc;
        std::filesystem::remove(tempPath, cleanupEc);
        core::Logger::LogHr(
            core::LogLevel::Error,
            kLogCategory,
            "MoveFileExW(config.json)",
            static_cast<std::int32_t>(HRESULT_FROM_WIN32(lastError)));
        return core::Result<void>::Err(
            core::ErrorCode::IoFailure,
            "Failed to atomically replace config file",
            static_cast<std::int32_t>(lastError));
    }

    return core::Result<void>::Ok();
}

core::VisualSettings ConfigManager::GetBuiltinPreset(core::PresetId preset) const {
    return BuiltinPresets::Get(preset);
}

std::string ConfigManager::ExportPresetJson(
    const core::VisualSettings& settings,
    bool includePositionAndWarp,
    const std::optional<core::RectF>& bounds) const {
    return PresetShare::ExportPresetJson(settings, includePositionAndWarp, bounds);
}

core::Result<core::VisualSettings> ConfigManager::ImportPresetJson(std::string_view json) const {
    return PresetShare::ImportPresetJson(json);
}

} // namespace lyrx::config
