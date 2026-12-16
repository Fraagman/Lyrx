#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace lyrx::ui {

class TapToSyncHud {
public:
    struct Callbacks {
        std::function<std::int64_t()> getCurrentTimestampMs;
        std::function<void(std::vector<core::LyricLine> stampedLines)> onSave;
        std::function<void()> onClose;
    };

    TapToSyncHud();
    ~TapToSyncHud();

    TapToSyncHud(const TapToSyncHud&) = delete;
    TapToSyncHud& operator=(const TapToSyncHud&) = delete;

    void Open(core::NativeWindowHandle ownerHwnd,
              const core::MediaTrackInfo& track,
              const core::LyricsDocument& plainDoc,
              const core::RectF& anchorScreenRectPx,
              Callbacks callbacks);
    void Close();
    void Tick();
    void RefreshTheme();

    [[nodiscard]] bool IsOpen() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::ui
