#pragma once

#include "core/Interfaces.hpp"

#include <atomic>
#include <memory>
#include <string>
#include <string_view>

namespace lyrx::ui {

class UpdateChecker final : public core::IUpdateChecker {
public:
    explicit UpdateChecker(
        core::IAppDispatcher& dispatcher,
        std::string repoOwner = "omraizada",
        std::string repoName = "Lyrx");
    ~UpdateChecker() override;

    UpdateChecker(const UpdateChecker&) = delete;
    UpdateChecker& operator=(const UpdateChecker&) = delete;

    void CheckForUpdatesAsync(
        std::string_view currentVersion,
        std::function<void(core::Result<core::UpdateReleaseInfo>)> callback) override;

    static bool IsNewerSemver(std::string_view candidateTag, std::string_view currentVersion);
    static void OpenReleasePage(std::string_view url);

private:
    struct Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace lyrx::ui
