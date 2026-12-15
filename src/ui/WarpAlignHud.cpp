#include "ui/WarpAlignHud.hpp"

#include "render/D2DWindowRenderer.hpp"
#include "render/PerspectiveWarp.hpp"

#include <windows.h>

namespace lyrx::ui {

void WarpAlignHud::SetCallbacks(Callbacks callbacks) {
    callbacks_ = std::move(callbacks);
}

void WarpAlignHud::BeginEdit(render::D2DWindowRenderer& renderer) {
    active_ = true;
    draggingCorner_ = -1;
    renderer.SetWarpEditMode(true);
    renderer.RenderFrame();
}

void WarpAlignHud::EndEdit(render::D2DWindowRenderer& renderer, bool commit) {
    if (!active_) {
        return;
    }
    draggingCorner_ = -1;
    active_ = false;

    if (commit) {
        renderer.SetWarpEditMode(false);
        const core::VisualSettings updated = renderer.GetVisualSettings();
        renderer.RenderFrame();
        if (callbacks_.onCommitted) {
            callbacks_.onCommitted(updated.warp);
        }
    } else {
        renderer.CancelWarpEdit();
        renderer.RenderFrame();
        if (callbacks_.onCancelled) {
            callbacks_.onCancelled();
        }
    }
}

bool WarpAlignHud::IsActive() const noexcept {
    return active_;
}

bool WarpAlignHud::IsDraggingCorner() const noexcept {
    return draggingCorner_ >= 0;
}

bool WarpAlignHud::OnMouseDown(render::D2DWindowRenderer& renderer, core::Vec2 pointDip) {
    if (!active_) {
        return false;
    }

    const int button = renderer.HitTestWarpHudButton(pointDip);
    if (button >= 0) {
        switch (static_cast<render::WarpHudButton>(button)) {
        case render::WarpHudButton::ResetFlat:
            renderer.ResetWarpFlat();
            renderer.RenderFrame();
            if (callbacks_.onChanged) {
                callbacks_.onChanged();
            }
            return true;
        case render::WarpHudButton::SnapEdges:
            renderer.SnapWarpEdges();
            renderer.RenderFrame();
            if (callbacks_.onChanged) {
                callbacks_.onChanged();
            }
            return true;
        case render::WarpHudButton::Cancel:
            EndEdit(renderer, false);
            return true;
        case render::WarpHudButton::Done:
            EndEdit(renderer, true);
            return true;
        default:
            break;
        }
    }

    const int corner = renderer.HitTestWarpCorner(pointDip);
    if (corner >= 0) {
        draggingCorner_ = corner;
        renderer.DragWarpCorner(corner, pointDip);
        renderer.RenderFrame();
        return true;
    }

    return false;
}

bool WarpAlignHud::OnMouseMove(render::D2DWindowRenderer& renderer, core::Vec2 pointDip) {
    if (!active_ || draggingCorner_ < 0) {
        return false;
    }
    renderer.DragWarpCorner(draggingCorner_, pointDip);
    renderer.RenderFrame();
    return true;
}

bool WarpAlignHud::OnMouseUp(render::D2DWindowRenderer& renderer, core::Vec2) {
    if (!active_ || draggingCorner_ < 0) {
        return false;
    }
    draggingCorner_ = -1;
    renderer.EndWarpCornerDrag();
    renderer.RenderFrame();
    if (callbacks_.onChanged) {
        callbacks_.onChanged();
    }
    return true;
}

bool WarpAlignHud::OnKeyDown(render::D2DWindowRenderer& renderer, std::uint32_t virtualKey) {
    if (!active_) {
        return false;
    }
    if (virtualKey == VK_ESCAPE) {
        EndEdit(renderer, false);
        return true;
    }
    if (virtualKey == VK_RETURN) {
        EndEdit(renderer, true);
        return true;
    }
    return false;
}

} // namespace lyrx::ui
