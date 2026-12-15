#include "config/SceneManager.hpp"

#include "config/BuiltinPresets.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <utility>

namespace lyrx::config {

namespace {

std::string TrimAscii(std::string_view text) {
    std::size_t start = 0;
    while (start < text.size() && std::isspace(static_cast<unsigned char>(text[start])) != 0) {
        ++start;
    }
    std::size_t end = text.size();
    while (end > start && std::isspace(static_cast<unsigned char>(text[end - 1])) != 0) {
        --end;
    }
    return std::string(text.substr(start, end - start));
}

bool IsValidBounds(const core::RectF& r) noexcept {
    return std::isfinite(r.x) &&
           std::isfinite(r.y) &&
           std::isfinite(r.width) &&
           std::isfinite(r.height) &&
           r.width > 0.0f &&
           r.height > 0.0f;
}

std::string Slugify(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool prevDash = true;
    for (const char ch : text) {
        const auto uch = static_cast<unsigned char>(ch);
        if (std::isalnum(uch) != 0) {
            out.push_back(static_cast<char>(std::tolower(uch)));
            prevDash = false;
        } else if (!prevDash) {
            out.push_back('-');
            prevDash = true;
        }
    }
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    if (out.empty()) {
        return "scene";
    }
    return out;
}

} // namespace

SceneManager::SceneManager(const core::AppConfig& config) {
    LoadFromConfig(config);
}

void SceneManager::LoadFromConfig(const core::AppConfig& config) {
    scenes_ = config.scenes;
    activeSceneId_.clear();
    if (!config.activeSceneId.empty() && FindById(config.activeSceneId) != nullptr) {
        activeSceneId_ = config.activeSceneId;
    }
}

void SceneManager::SaveToConfig(core::AppConfig& config) const {
    config.scenes = scenes_;
    config.activeSceneId = activeSceneId_;
}

const std::vector<core::SceneProfile>& SceneManager::GetScenes() const noexcept {
    return scenes_;
}

std::size_t SceneManager::Count() const noexcept {
    return scenes_.size();
}

const std::string& SceneManager::GetActiveSceneId() const noexcept {
    return activeSceneId_;
}

const core::SceneProfile* SceneManager::GetActiveScene() const {
    if (activeSceneId_.empty()) {
        return nullptr;
    }
    return FindById(activeSceneId_);
}

const core::SceneProfile* SceneManager::FindById(std::string_view sceneId) const {
    const auto it = std::find_if(scenes_.begin(), scenes_.end(), [sceneId](const auto& s) {
        return s.id == sceneId;
    });
    return it != scenes_.end() ? &(*it) : nullptr;
}

core::SceneProfile* SceneManager::FindById(std::string_view sceneId) {
    const auto it = std::find_if(scenes_.begin(), scenes_.end(), [sceneId](const auto& s) {
        return s.id == sceneId;
    });
    return it != scenes_.end() ? &(*it) : nullptr;
}

const core::SceneProfile* SceneManager::FindByName(std::string_view name) const {
    const auto it = std::find_if(scenes_.begin(), scenes_.end(), [name](const auto& s) {
        return s.name == name;
    });
    return it != scenes_.end() ? &(*it) : nullptr;
}

std::vector<const core::SceneProfile*> SceneManager::FindByMonitor(std::string_view monitorKey) const {
    std::vector<const core::SceneProfile*> matches;
    for (const auto& scene : scenes_) {
        if (scene.monitorKey == monitorKey) {
            matches.push_back(&scene);
        }
    }
    return matches;
}

core::Result<core::SceneProfile> SceneManager::AddScene(
    std::string name,
    std::string monitorKey,
    const core::RectF& windowBounds,
    const core::VisualSettings& visual,
    std::optional<std::string> customId) {
    std::string trimmedName = TrimAscii(name);
    if (trimmedName.empty()) {
        return core::Result<core::SceneProfile>::Err(
            core::ErrorCode::InvalidArgument,
            "Scene name cannot be empty");
    }
    if (!IsValidBounds(windowBounds)) {
        return core::Result<core::SceneProfile>::Err(
            core::ErrorCode::InvalidArgument,
            "Scene windowBounds must have finite positive width and height");
    }

    std::string sceneId;
    if (customId.has_value()) {
        sceneId = TrimAscii(*customId);
        if (sceneId.empty()) {
            return core::Result<core::SceneProfile>::Err(
                core::ErrorCode::InvalidArgument,
                "Custom scene id cannot be empty");
        }
        if (FindById(sceneId) != nullptr) {
            return core::Result<core::SceneProfile>::Err(
                core::ErrorCode::InvalidArgument,
                "Scene id already exists");
        }
    } else {
        sceneId = GenerateUniqueId(trimmedName);
    }

    core::SceneProfile profile;
    profile.id = std::move(sceneId);
    profile.name = std::move(trimmedName);
    profile.monitorKey = std::move(monitorKey);
    profile.windowBounds = windowBounds;
    profile.visual = visual;

    scenes_.push_back(profile);
    return core::Result<core::SceneProfile>::Ok(profile);
}

core::Result<core::SceneProfile> SceneManager::CreateSceneFromPreset(
    std::string name,
    core::PresetId preset,
    std::string monitorKey,
    const core::RectF& windowBounds) {
    return AddScene(
        std::move(name),
        std::move(monitorKey),
        windowBounds,
        BuiltinPresets::Get(preset));
}

core::Result<void> SceneManager::UpdateScene(
    std::string_view sceneId,
    std::string_view monitorKey,
    const core::RectF& windowBounds,
    const core::VisualSettings& visual) {
    if (!IsValidBounds(windowBounds)) {
        return core::Result<void>::Err(
            core::ErrorCode::InvalidArgument,
            "Scene windowBounds must have finite positive width and height");
    }
    auto* existing = FindById(sceneId);
    if (existing == nullptr) {
        return core::Result<void>::Err(core::ErrorCode::NotFound, "Scene not found");
    }
    existing->monitorKey = std::string(monitorKey);
    existing->windowBounds = windowBounds;
    existing->visual = visual;
    return core::Result<void>::Ok();
}

core::Result<void> SceneManager::UpdateSceneProfile(const core::SceneProfile& profile) {
    std::string trimmedName = TrimAscii(profile.name);
    if (profile.id.empty() || trimmedName.empty()) {
        return core::Result<void>::Err(
            core::ErrorCode::InvalidArgument,
            "Scene id and name cannot be empty");
    }
    if (!IsValidBounds(profile.windowBounds)) {
        return core::Result<void>::Err(
            core::ErrorCode::InvalidArgument,
            "Scene windowBounds must have finite positive width and height");
    }
    auto* existing = FindById(profile.id);
    if (existing == nullptr) {
        return core::Result<void>::Err(core::ErrorCode::NotFound, "Scene not found");
    }
    *existing = profile;
    existing->name = std::move(trimmedName);
    return core::Result<void>::Ok();
}

core::Result<void> SceneManager::RenameScene(std::string_view sceneId, std::string newName) {
    std::string trimmed = TrimAscii(newName);
    if (trimmed.empty()) {
        return core::Result<void>::Err(
            core::ErrorCode::InvalidArgument,
            "New scene name cannot be empty");
    }
    auto* existing = FindById(sceneId);
    if (existing == nullptr) {
        return core::Result<void>::Err(core::ErrorCode::NotFound, "Scene not found");
    }
    existing->name = std::move(trimmed);
    return core::Result<void>::Ok();
}

core::Result<void> SceneManager::DeleteScene(std::string_view sceneId) {
    const auto it = std::find_if(scenes_.begin(), scenes_.end(), [sceneId](const auto& s) {
        return s.id == sceneId;
    });
    if (it == scenes_.end()) {
        return core::Result<void>::Err(core::ErrorCode::NotFound, "Scene not found");
    }
    if (activeSceneId_ == it->id) {
        activeSceneId_.clear();
    }
    scenes_.erase(it);
    return core::Result<void>::Ok();
}

core::Result<core::SceneProfile> SceneManager::ActivateScene(std::string_view sceneId) {
    const auto* existing = FindById(sceneId);
    if (existing == nullptr) {
        return core::Result<core::SceneProfile>::Err(core::ErrorCode::NotFound, "Scene not found");
    }
    activeSceneId_ = existing->id;
    return core::Result<core::SceneProfile>::Ok(*existing);
}

void SceneManager::ClearActiveScene() noexcept {
    activeSceneId_.clear();
}

std::string SceneManager::GenerateUniqueId(std::string_view name) const {
    const std::string base = Slugify(name);
    if (FindById(base) == nullptr) {
        return base;
    }
    for (std::size_t suffix = 2;; ++suffix) {
        std::string candidate = base + "-" + std::to_string(suffix);
        if (FindById(candidate) == nullptr) {
            return candidate;
        }
    }
}

} // namespace lyrx::config
