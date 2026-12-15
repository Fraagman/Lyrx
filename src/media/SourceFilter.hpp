#pragma once

#include "core/Types.hpp"

#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace lyrx::media {

class SourceFilter {
public:
    void Configure(core::SourceFilterMode mode, std::vector<std::string> appIds);
    [[nodiscard]] bool IsAllowed(std::string_view sourceAppUserModelId) const;

private:
    static std::string ToLowerAscii(std::string_view sv);

    mutable std::mutex mutex_;
    core::SourceFilterMode mode_ = core::SourceFilterMode::AllPlayers;
    std::vector<std::string> appIdsLower_;
};

} // namespace lyrx::media
