#pragma once

#include "core/Types.hpp"

#include <array>
#include <optional>
#include <string_view>

namespace lyrx::config {

struct PresetDescriptor {
    core::PresetId id = core::PresetId::Ghost;
    std::string_view key;
    std::string_view displayName;
    std::string_view description;
};

class BuiltinPresets {
public:
    static constexpr std::size_t kPresetCount = 7;

    [[nodiscard]] static core::VisualSettings Get(core::PresetId preset);
    [[nodiscard]] static const std::array<PresetDescriptor, kPresetCount>& AllDescriptors() noexcept;
    [[nodiscard]] static const PresetDescriptor& GetDescriptor(core::PresetId preset) noexcept;

    [[nodiscard]] static std::string_view ToKey(core::PresetId preset) noexcept;
    [[nodiscard]] static std::optional<core::PresetId> FromKey(std::string_view key) noexcept;
    [[nodiscard]] static std::string_view DisplayName(core::PresetId preset) noexcept;
};

} // namespace lyrx::config
