#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <functional>

namespace lyrx::render {
class D2DWindowRenderer;
}

namespace lyrx::ui {

class WarpAlignHud {
public:
    struct Callbacks {
        std::function<void(const core::WarpSettings&)> onCommitted;
        std::function<void()> onCancelled;
        std::function<void()> onChanged;
    };

    void SetCallbacks(Callbacks callbacks);
    void BeginEdit(render::D2DWindowRenderer& renderer);
    void EndEdit(render::D2DWindowRenderer& renderer, bool commit);

    [[nodiscard]] bool IsActive() const noexcept;
    [[nodiscard]] bool IsDraggingCorner() const noexcept;

    bool OnMouseDown(render::D2DWindowRenderer& renderer, core::Vec2 pointDip);
    bool OnMouseMove(render::D2DWindowRenderer& renderer, core::Vec2 pointDip);
    bool OnMouseUp(render::D2DWindowRenderer& renderer, core::Vec2 pointDip);
    bool OnKeyDown(render::D2DWindowRenderer& renderer, std::uint32_t virtualKey);

private:
    Callbacks callbacks_;
    bool active_ = false;
    int draggingCorner_ = -1;
};

} // namespace lyrx::ui
