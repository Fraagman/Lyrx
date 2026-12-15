#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::config {

class SceneManager {
public:
    SceneManager() = default;
    explicit SceneManager(const core::AppConfig& config);

    void LoadFromConfig(const core::AppConfig& config);
    void SaveToConfig(core::AppConfig& config) const;

    [[nodiscard]] const std::vector<core::SceneProfile>& GetScenes() const noexcept;
    [[nodiscard]] std::size_t Count() const noexcept;
    [[nodiscard]] const std::string& GetActiveSceneId() const noexcept;
    [[nodiscard]] const core::SceneProfile* GetActiveScene() const;

    [[nodiscard]] const core::SceneProfile* FindById(std::string_view sceneId) const;
    [[nodiscard]] core::SceneProfile* FindById(std::string_view sceneId);
    [[nodiscard]] const core::SceneProfile* FindByName(std::string_view name) const;
    [[nodiscard]] std::vector<const core::SceneProfile*> FindByMonitor(std::string_view monitorKey) const;

    core::Result<core::SceneProfile> AddScene(
        std::string name,
        std::string monitorKey,
        const core::RectF& windowBounds,
        const core::VisualSettings& visual,
        std::optional<std::string> customId = std::nullopt);

    core::Result<core::SceneProfile> CreateSceneFromPreset(
        std::string name,
        core::PresetId preset,
        std::string monitorKey,
        const core::RectF& windowBounds);

    core::Result<void> UpdateScene(
        std::string_view sceneId,
        std::string_view monitorKey,
        const core::RectF& windowBounds,
        const core::VisualSettings& visual);

    core::Result<void> UpdateSceneProfile(const core::SceneProfile& profile);
    core::Result<void> RenameScene(std::string_view sceneId, std::string newName);
    core::Result<void> DeleteScene(std::string_view sceneId);

    core::Result<core::SceneProfile> ActivateScene(std::string_view sceneId);
    void ClearActiveScene() noexcept;

private:
    [[nodiscard]] std::string GenerateUniqueId(std::string_view name) const;

    std::vector<core::SceneProfile> scenes_;
    std::string activeSceneId_;
};

} // namespace lyrx::config
