#pragma once

#include "core/Interfaces.hpp"
#include "core/Types.hpp"

#include <functional>
#include <memory>
#include <string>

namespace lyrx::ui {

struct SettingsCallbacks {
    std::function<void(const core::AppConfig&)> onConfigChanged;
    std::function<void(core::PresetId)> onApplyPreset;
    std::function<void(const std::string& sceneName)> onSaveCurrentScene;
    std::function<void(const std::string& sceneId)> onActivateScene;
    std::function<void(const std::string& sceneId)> onDeleteScene;
    std::function<void(const std::string& sceneId, const std::string& newName)> onRenameScene;
    std::function<void()> onToggleWarpAlign;
    std::function<void()> onResetWarpFlat;
    std::function<void()> onOpenLocalLyricsFolder;
    std::function<std::string(bool includePositionAndWarp)> onExportPresetJson;
    std::function<core::Result<void>(const std::string& json)> onImportPresetJson;
    std::function<void(std::function<void(core::Result<core::UpdateReleaseInfo>)>)> onCheckUpdates;
    std::function<void(const std::string& url)> onOpenUrl;
};

class SettingsWindow final : public core::ISettingsWindow {
public:
    SettingsWindow(std::string appVersion = "0.1.0", bool isPortableMode = false);
    ~SettingsWindow() override;

    SettingsWindow(const SettingsWindow&) = delete;
    SettingsWindow& operator=(const SettingsWindow&) = delete;

    void SetCallbacks(SettingsCallbacks callbacks);
    void SyncConfig(const core::AppConfig& config);
    void SetWarpAlignActive(bool active);

    void OpenOrFocus(core::NativeWindowHandle parentHwnd, const core::AppConfig& currentConfig) override;
    void Close() override;
    [[nodiscard]] bool IsOpen() const override;

    // Diagnostic helper for verifying zero idle D3D11/ImGui retention after Close().
    [[nodiscard]] bool HasActiveGpuResources() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::ui
