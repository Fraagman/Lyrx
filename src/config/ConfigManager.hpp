#pragma once

#include "core/Interfaces.hpp"

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace lyrx::config {

class ConfigManager final : public core::IConfigStore {
public:
    static constexpr int kConfigSchemaVersion = 1;

    ConfigManager();
    explicit ConfigManager(std::filesystem::path configPath);
    ~ConfigManager() override = default;

    [[nodiscard]] const std::filesystem::path& GetConfigPath() const noexcept;
    [[nodiscard]] static core::AppConfig CreateDefaultConfig();

    core::Result<core::AppConfig> Load() override;
    core::Result<void> Save(const core::AppConfig& config) override;

    [[nodiscard]] core::VisualSettings GetBuiltinPreset(core::PresetId preset) const override;
    [[nodiscard]] std::string ExportPresetJson(
        const core::VisualSettings& settings,
        bool includePositionAndWarp,
        const std::optional<core::RectF>& bounds) const override;
    core::Result<core::VisualSettings> ImportPresetJson(std::string_view json) const override;

private:
    std::filesystem::path configPath_;
};

} // namespace lyrx::config
