#pragma once

#include "core/Types.hpp"

#include <array>
#include <memory>

struct ID2D1DeviceContext;
struct IDWriteFactory;

namespace lyrx::render {

enum class WarpHudButton : int {
    None = -1,
    ResetFlat = 0,
    SnapEdges = 1,
    Cancel = 2,
    Done = 3
};

class PerspectiveWarp {
public:
    PerspectiveWarp();
    ~PerspectiveWarp();

    PerspectiveWarp(const PerspectiveWarp&) = delete;
    PerspectiveWarp& operator=(const PerspectiveWarp&) = delete;

    void Initialize(IDWriteFactory* dwriteFactory);
    void Shutdown();
    void InvalidateDeviceResources();

    void SetWarpEditMode(bool active, const core::WarpSettings& currentWarp);
    [[nodiscard]] bool IsWarpEditMode() const noexcept;
    [[nodiscard]] bool IsDraggingCorner() const noexcept;
    [[nodiscard]] const core::WarpSettings& GetSnapshotBeforeEdit() const noexcept;

    [[nodiscard]] int HitTestWarpCorner(
        core::Vec2 pointDip,
        core::Vec2 viewportDip,
        const core::WarpSettings& warp) const;

    void DragWarpCorner(
        int cornerIndex,
        core::Vec2 pointDip,
        core::Vec2 viewportDip,
        core::WarpSettings& inOutWarp);

    void EndCornerDrag() noexcept;

    [[nodiscard]] WarpHudButton HitTestHudButton(
        core::Vec2 pointDip,
        core::Vec2 viewportDip,
        const core::WarpSettings& warp) const;

    static void ResetFlat(core::WarpSettings& inOutWarp);
    static void SnapEdges(core::WarpSettings& inOutWarp);

    // Returns true if warp transform should be applied to the scene.
    [[nodiscard]] static bool ShouldApplyWarp(const core::WarpSettings& warp, bool editMode) noexcept;

    // Captures unwarped scene into an offscreen ID2D1CommandList before drawing to targetBitmap.
    bool BeginSceneCapture(ID2D1DeviceContext* ctx, core::Vec2 viewportDip);
    void EndSceneCapture(ID2D1DeviceContext* ctx);

    // Draws the captured scene through CLSID_D2D13DTransform with safe-bounds clipping to the warped quad.
    void DrawWarpedScene(
        ID2D1DeviceContext* ctx,
        core::Vec2 viewportDip,
        const core::WarpSettings& warp);

    // Draws wireframe quad, projective alignment grid, 4 corner handles, and floating pill controls.
    void DrawAlignmentHud(
        ID2D1DeviceContext* ctx,
        core::Vec2 viewportDip,
        const core::WarpSettings& warp,
        const core::ColorRgba& accentColor);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::render
