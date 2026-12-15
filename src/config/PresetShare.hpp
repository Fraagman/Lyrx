#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace lyrx::config {

struct ImportedPreset {
    core::VisualSettings visual;
    std::optional<core::RectF> windowBounds;
    bool includesPositionAndWarp = false;
};

class PresetShare {
public:
    static constexpr int kPresetSchemaVersion = 1;

    [[nodiscard]] static std::string ExportPresetJson(
        const core::VisualSettings& settings,
        bool includePositionAndWarp = false,
        const std::optional<core::RectF>& bounds = std::nullopt);

    [[nodiscard]] static core::Result<ImportedPreset> ImportPresetBundleJson(std::string_view json);
    [[nodiscard]] static core::Result<core::VisualSettings> ImportPresetJson(std::string_view json);
};

} // namespace lyrx::config
