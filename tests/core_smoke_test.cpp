// Verifies zero header collisions when combining core interfaces with all module/third-party headers.
#include "core/Interfaces.hpp"
#include "core/Logger.hpp"
#include "core/PathManager.hpp"
#include "core/Result.hpp"
#include "core/SingleInstance.hpp"
#include "core/Types.hpp"

#include "media/ClockInterpolator.hpp"
#include "media/MetadataSanitizer.hpp"
#include "media/SourceFilter.hpp"

#include <windows.h>
#include <unknwn.h>
#include <d2d1_1.h>
#include <d3d11_1.h>
#include <dcomp.h>
#include <winrt/Windows.Media.Control.h>

#include <nlohmann/json.hpp>
#include <ryml.hpp>
#include <imgui.h>

#include <cassert>
#include <iostream>

int main() {
    lyrx::core::PathManager::Initialize();
    assert(!lyrx::core::PathManager::GetBaseDataDir().empty());

    const auto meta = lyrx::media::MetadataSanitizer::Sanitize(
        "Artist Name - Song Title (Official Music Video) | Label",
        "Artist Name - Topic");
    assert(meta.title == "Song Title");
    assert(meta.artist == "Artist Name");

    lyrx::media::SourceFilter filter;
    filter.Configure(lyrx::core::SourceFilterMode::IgnoreList, {"Discord.exe"});
    assert(!filter.IsAllowed("Discord.exe"));
    assert(filter.IsAllowed("Spotify.exe"));

    lyrx::media::ClockInterpolator clock;
    clock.UpdateFromSmtc(10000, 180000, lyrx::core::PlaybackStatus::Paused, 1.0, 0);
    assert(clock.GetCurrentPositionMs() == 10000);

    std::cout << "lyrx_core_smoke passed (headers, sanitizer, filter, interpolator).\n";
    return 0;
}
