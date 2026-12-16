#pragma once

#include "core/Types.hpp"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace lyrx::ui {

struct FlyoutMenuState {
    core::PresetId activePreset = core::PresetId::Ghost;
    std::string activeSceneId;
    std::vector<core::SceneProfile> scenes;
    bool warpAlignActive = false;
    bool clickThroughLocked = false;
    bool hoverBarEnabled = true;
    bool plainLyricsActive = false;
};

struct FlyoutMenuCallbacks {
    std::function<void(const std::string& sceneId)> onSelectScene;
    std::function<void(core::PresetId preset)> onSelectPreset;
    std::function<void()> onToggleAlignSurface;
    std::function<void()> onToggleClickThrough;
    std::function<void()> onToggleHoverBar;
    std::function<void()> onOpenTapToSync;
    std::function<void()> onOpenSettings;
    std::function<void()> onExit;
};

class FlyoutMenu {
public:
    FlyoutMenu();
    ~FlyoutMenu();

    FlyoutMenu(const FlyoutMenu&) = delete;
    FlyoutMenu& operator=(const FlyoutMenu&) = delete;

    void ShowAt(
        core::NativeWindowHandle ownerHwnd,
        int screenX,
        int screenY,
        const FlyoutMenuState& state,
        FlyoutMenuCallbacks callbacks);
    void Close();
    [[nodiscard]] bool IsOpen() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::ui
