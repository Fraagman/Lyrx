#pragma once

#include "core/Result.hpp"
#include "core/Types.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace lyrx::lyrics {

struct LocalLoadedCandidate {
    core::LyricsCandidateInfo info;
    core::LyricsDocument document;
    std::filesystem::path filePath;
};

struct LocalLoadResult {
    core::LyricsDocument document;
    std::vector<LocalLoadedCandidate> candidates;
};

class LocalLyricsLoader {
public:
    explicit LocalLyricsLoader(std::filesystem::path localDir = {});

    // Scans the local lyrics directory for .lyricsfile.yaml, .lrc, or .txt
    // matching normalized "Artist - Title" or "Title".
    [[nodiscard]] core::Result<LocalLoadResult> LoadForTrack(const core::MediaTrackInfo& track) const;

    [[nodiscard]] const std::filesystem::path& GetLocalDir() const noexcept;

private:
    std::filesystem::path localDir_;
};

} // namespace lyrx::lyrics
