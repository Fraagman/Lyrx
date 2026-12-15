#include "media/SourceFilter.hpp"

#include <algorithm>
#include <cctype>

namespace lyrx::media {

std::string SourceFilter::ToLowerAscii(std::string_view sv) {
    std::string out(sv);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

void SourceFilter::Configure(core::SourceFilterMode mode, std::vector<std::string> appIds) {
    std::vector<std::string> lowered;
    lowered.reserve(appIds.size());
    for (const auto& id : appIds) {
        if (!id.empty()) {
            lowered.push_back(ToLowerAscii(id));
        }
    }

    std::scoped_lock lock(mutex_);
    mode_ = mode;
    appIdsLower_ = std::move(lowered);
}

bool SourceFilter::IsAllowed(std::string_view sourceAppUserModelId) const {
    std::scoped_lock lock(mutex_);
    if (mode_ == core::SourceFilterMode::AllPlayers) {
        return true;
    }

    const std::string needle = ToLowerAscii(sourceAppUserModelId);
    const bool matched = std::any_of(appIdsLower_.begin(), appIdsLower_.end(), [&](const std::string& entry) {
        return needle.find(entry) != std::string::npos;
    });

    if (mode_ == core::SourceFilterMode::IgnoreList) {
        return !matched;
    }
    return matched;
}

} // namespace lyrx::media
