#include "render/PerspectiveWarp.hpp"

#include "core/Logger.hpp"

#include <windows.h>

#include <d2d1_1.h>
#include <d2d1effects.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>

namespace lyrx::render {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kPi = 3.14159265358979323846f;
constexpr float kCornerHitRadiusDip = 16.0f;
constexpr float kEdgeSnapThreshold = 0.035f;

struct Mat3 {
    // Row-major: [row][col], column vector p' = M * p
    float m[3][3]{
        {1.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f},
        {0.0f, 0.0f, 1.0f}
    };
};

Mat3 MultiplyMat3(const Mat3& a, const Mat3& b) {
    Mat3 out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            out.m[r][c] =
                a.m[r][0] * b.m[0][c] +
                a.m[r][1] * b.m[1][c] +
                a.m[r][2] * b.m[2][c];
        }
    }
    return out;
}

core::Vec2 ProjectPoint(const Mat3& h, float x, float y) {
    const float px = h.m[0][0] * x + h.m[0][1] * y + h.m[0][2];
    const float py = h.m[1][0] * x + h.m[1][1] * y + h.m[1][2];
    const float pw = h.m[2][0] * x + h.m[2][1] * y + h.m[2][2];
    if (std::abs(pw) < 1e-5f) {
        return core::Vec2{px, py};
    }
    return core::Vec2{px / pw, py / pw};
}

// Computes projective homography mapping [0, W] x [0, H] -> dst[0..3] (TL, TR, BR, BL).
Mat3 ComputeRectToQuadHomography(float width, float height, const core::Quad2D& dstDip) {
    const float safeW = std::max(1.0f, width);
    const float safeH = std::max(1.0f, height);

    const float x0 = dstDip[0].x;
    const float y0 = dstDip[0].y;
    const float x1 = dstDip[1].x;
    const float y1 = dstDip[1].y;
    const float x2 = dstDip[2].x;
    const float y2 = dstDip[2].y;
    const float x3 = dstDip[3].x;
    const float y3 = dstDip[3].y;

    const float dx1 = x1 - x2;
    const float dx2 = x3 - x2;
    const float sx = x0 - x1 + x2 - x3;

    const float dy1 = y1 - y2;
    const float dy2 = y3 - y2;
    const float sy = y0 - y1 + y2 - y3;

    const float denom = dx1 * dy2 - dx2 * dy1;
    if (std::abs(denom) < 1e-4f) {
        return Mat3{};
    }

    const float g = (sx * dy2 - sy * dx2) / denom;
    const float h = (dx1 * sy - dy1 * sx) / denom;

    // Guard against non-convex/self-intersecting quads where projective w flips sign.
    if ((1.0f + g) <= 0.05f || (1.0f + h) <= 0.05f || (1.0f + g + h) <= 0.05f) {
        return Mat3{};
    }

    const float a = x1 - x0 + g * x1;
    const float b = x3 - x0 + h * x3;
    const float c = x0;
    const float d = y1 - y0 + g * y1;
    const float e = y3 - y0 + h * y3;
    const float f = y0;

    Mat3 unitToQuad{};
    unitToQuad.m[0][0] = a;  unitToQuad.m[0][1] = b;  unitToQuad.m[0][2] = c;
    unitToQuad.m[1][0] = d;  unitToQuad.m[1][1] = e;  unitToQuad.m[1][2] = f;
    unitToQuad.m[2][0] = g;  unitToQuad.m[2][1] = h;  unitToQuad.m[2][2] = 1.0f;

    Mat3 rectToUnit{};
    rectToUnit.m[0][0] = 1.0f / safeW;
    rectToUnit.m[1][1] = 1.0f / safeH;

    return MultiplyMat3(unitToQuad, rectToUnit);
}

// Applies Yaw/Pitch/Roll + PerspectiveDepth around card center to source corners.
core::Quad2D ComputeTiltedCornersDip(core::Vec2 viewportDip, const core::WarpSettings& warp) {
    const float w = std::max(1.0f, viewportDip.x);
    const float h = std::max(1.0f, viewportDip.y);
    const float cx = w * 0.5f;
    const float cy = h * 0.5f;

    const std::array<core::Vec2, 4> baseCorners{
        core::Vec2{0.0f, 0.0f},
        core::Vec2{w, 0.0f},
        core::Vec2{w, h},
        core::Vec2{0.0f, h}
    };

    const bool hasAngles =
        std::abs(warp.yawDeg) > 0.01f ||
        std::abs(warp.pitchDeg) > 0.01f ||
        std::abs(warp.rollDeg) > 0.01f;
    if (!hasAngles) {
        return baseCorners;
    }

    const float yaw = warp.yawDeg * (kPi / 180.0f);
    const float pitch = warp.pitchDeg * (kPi / 180.0f);
    const float roll = warp.rollDeg * (kPi / 180.0f);

    const float cyaw = std::cos(yaw), syaw = std::sin(yaw);
    const float cpitch = std::cos(pitch), spitch = std::sin(pitch);
    const float croll = std::cos(roll), sroll = std::sin(roll);
    const float depth = std::max(150.0f, warp.perspectiveDepth);

    core::Quad2D out{};
    for (std::size_t i = 0; i < 4; ++i) {
        float x = baseCorners[i].x - cx;
        float y = baseCorners[i].y - cy;
        float z = 0.0f;

        // Roll (Z)
        const float xr = x * croll - y * sroll;
        const float yr = x * sroll + y * croll;
        x = xr;
        y = yr;

        // Pitch (X)
        const float yp = y * cpitch - z * spitch;
        const float zp = y * spitch + z * cpitch;
        y = yp;
        z = zp;

        // Yaw (Y)
        const float xy = x * cyaw + z * syaw;
        const float zy = -x * syaw + z * cyaw;
        x = xy;
        z = zy;

        const float denom = std::max(50.0f, depth + z);
        const float scale = depth / denom;
        out[i] = core::Vec2{cx + x * scale, cy + y * scale};
    }
    return out;
}

core::Quad2D ComputeEffectiveQuadDip(core::Vec2 viewportDip, const core::WarpSettings& warp) {
    const float w = std::max(1.0f, viewportDip.x);
    const float h = std::max(1.0f, viewportDip.y);

    const core::Quad2D tiltedDip = ComputeTiltedCornersDip(viewportDip, warp);
    const core::Quad2D userQuadDip{
        core::Vec2{warp.quad[0].x * w, warp.quad[0].y * h},
        core::Vec2{warp.quad[1].x * w, warp.quad[1].y * h},
        core::Vec2{warp.quad[2].x * w, warp.quad[2].y * h},
        core::Vec2{warp.quad[3].x * w, warp.quad[3].y * h}
    };

    const Mat3 hUser = ComputeRectToQuadHomography(w, h, userQuadDip);
    core::Quad2D combined{};
    for (std::size_t i = 0; i < 4; ++i) {
        combined[i] = ProjectPoint(hUser, tiltedDip[i].x, tiltedDip[i].y);
    }
    return combined;
}

D2D1_MATRIX_4X4_F EmbedHomography4x4(const Mat3& h) {
    // D2D1_MATRIX_4X4_F uses row-vector multiplication [x y 0 1] * M.
    D2D1_MATRIX_4X4_F m{};
    m._11 = h.m[0][0]; m._12 = h.m[1][0]; m._13 = 0.0f; m._14 = h.m[2][0];
    m._21 = h.m[0][1]; m._22 = h.m[1][1]; m._23 = 0.0f; m._24 = h.m[2][1];
    m._31 = 0.0f;      m._32 = 0.0f;      m._33 = 1.0f; m._34 = 0.0f;
    m._41 = h.m[0][2]; m._42 = h.m[1][2]; m._43 = 0.0f; m._44 = h.m[2][2];
    return m;
}

bool IsQuadFlat(const core::Quad2D& q) {
    constexpr float kEps = 1e-4f;
    return std::abs(q[0].x - 0.0f) < kEps && std::abs(q[0].y - 0.0f) < kEps &&
           std::abs(q[1].x - 1.0f) < kEps && std::abs(q[1].y - 0.0f) < kEps &&
           std::abs(q[2].x - 1.0f) < kEps && std::abs(q[2].y - 1.0f) < kEps &&
           std::abs(q[3].x - 0.0f) < kEps && std::abs(q[3].y - 1.0f) < kEps;
}

core::RectF ComputePillRect(core::Vec2 viewportDip, const core::WarpSettings& warp) {
    const float pillW = std::min(320.0f, std::max(220.0f, viewportDip.x - 24.0f));
    const float pillH = 30.0f;
    const float pillX = (viewportDip.x - pillW) * 0.5f;

    // Place pill near bottom unless bottom quad corners overlap that strip, then move to top.
    const float bottomY = std::max(8.0f, viewportDip.y - pillH - 10.0f);
    const float minBottomCornerY = std::min(warp.quad[2].y, warp.quad[3].y) * viewportDip.y;
    const float pillY = (minBottomCornerY > bottomY - 10.0f && viewportDip.y > 110.0f)
        ? 10.0f
        : bottomY;

    return core::RectF{pillX, pillY, pillW, pillH};
}

} // namespace

struct PerspectiveWarp::Impl {
    bool editMode = false;
    int activeCorner = -1;
    bool dragging = false;
    core::WarpSettings snapshotBeforeEdit{};

    ComPtr<IDWriteFactory> dwriteFactory;
    ComPtr<IDWriteTextFormat> hudLabelFormat;

    ComPtr<ID2D1CommandList> sceneCommandList;
    ComPtr<ID2D1Image> savedTarget;
    D2D1_MATRIX_3X2_F savedTransform{};
    bool capturingScene = false;

    ComPtr<ID2D1Effect> transform3DEffect;
    ComPtr<ID2D1SolidColorBrush> hudBrush;

    bool EnsureEffects(ID2D1DeviceContext* ctx) {
        if (!ctx) {
            return false;
        }
        if (!transform3DEffect) {
            HRESULT hr = ctx->CreateEffect(
                CLSID_D2D13DTransform,
                transform3DEffect.ReleaseAndGetAddressOf());
            if (FAILED(hr)) {
                core::Logger::LogHr(core::LogLevel::Warn, "Render", "CreateEffect(3DTransform)", hr);
                transform3DEffect.Reset();
                return false;
            }
        }
        if (!hudBrush) {
            if (FAILED(ctx->CreateSolidColorBrush(
                    D2D1::ColorF(1.0f, 1.0f, 1.0f, 1.0f),
                    hudBrush.ReleaseAndGetAddressOf()))) {
                return false;
            }
        }
        return true;
    }

    void EnsureHudTextFormat() {
        if (!dwriteFactory || hudLabelFormat) {
            return;
        }
        HRESULT hr = dwriteFactory->CreateTextFormat(
            L"Segoe UI Variable",
            nullptr,
            DWRITE_FONT_WEIGHT_SEMI_BOLD,
            DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL,
            11.5f,
            L"",
            hudLabelFormat.ReleaseAndGetAddressOf());
        if (FAILED(hr)) {
            dwriteFactory->CreateTextFormat(
                L"Segoe UI",
                nullptr,
                DWRITE_FONT_WEIGHT_SEMI_BOLD,
                DWRITE_FONT_STYLE_NORMAL,
                DWRITE_FONT_STRETCH_NORMAL,
                11.5f,
                L"",
                hudLabelFormat.ReleaseAndGetAddressOf());
        }
        if (hudLabelFormat) {
            hudLabelFormat->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            hudLabelFormat->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            hudLabelFormat->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
    }
};

PerspectiveWarp::PerspectiveWarp()
    : impl_(std::make_unique<Impl>()) {}

PerspectiveWarp::~PerspectiveWarp() {
    Shutdown();
}

void PerspectiveWarp::Initialize(IDWriteFactory* dwriteFactory) {
    impl_->dwriteFactory = dwriteFactory;
    impl_->EnsureHudTextFormat();
}

void PerspectiveWarp::Shutdown() {
    InvalidateDeviceResources();
    if (impl_) {
        impl_->hudLabelFormat.Reset();
        impl_->dwriteFactory.Reset();
    }
}

void PerspectiveWarp::InvalidateDeviceResources() {
    if (!impl_) {
        return;
    }
    impl_->sceneCommandList.Reset();
    impl_->savedTarget.Reset();
    impl_->capturingScene = false;
    impl_->transform3DEffect.Reset();
    impl_->hudBrush.Reset();
}

void PerspectiveWarp::SetWarpEditMode(bool active, const core::WarpSettings& currentWarp) {
    if (active && !impl_->editMode) {
        impl_->snapshotBeforeEdit = currentWarp;
    }
    impl_->editMode = active;
    if (!active) {
        impl_->activeCorner = -1;
        impl_->dragging = false;
    }
}

bool PerspectiveWarp::IsWarpEditMode() const noexcept {
    return impl_->editMode;
}

bool PerspectiveWarp::IsDraggingCorner() const noexcept {
    return impl_->editMode && impl_->dragging;
}

const core::WarpSettings& PerspectiveWarp::GetSnapshotBeforeEdit() const noexcept {
    return impl_->snapshotBeforeEdit;
}

int PerspectiveWarp::HitTestWarpCorner(
    core::Vec2 pointDip,
    core::Vec2 viewportDip,
    const core::WarpSettings& warp) const {
    if (!impl_->editMode) {
        return -1;
    }
    const float w = std::max(1.0f, viewportDip.x);
    const float h = std::max(1.0f, viewportDip.y);
    const float maxDistSq = kCornerHitRadiusDip * kCornerHitRadiusDip;

    int bestIdx = -1;
    float bestDistSq = maxDistSq;
    for (int i = 0; i < 4; ++i) {
        const float cx = warp.quad[static_cast<std::size_t>(i)].x * w;
        const float cy = warp.quad[static_cast<std::size_t>(i)].y * h;
        const float dx = pointDip.x - cx;
        const float dy = pointDip.y - cy;
        const float d2 = dx * dx + dy * dy;
        if (d2 <= bestDistSq) {
            bestDistSq = d2;
            bestIdx = i;
        }
    }
    return bestIdx;
}

void PerspectiveWarp::DragWarpCorner(
    int cornerIndex,
    core::Vec2 pointDip,
    core::Vec2 viewportDip,
    core::WarpSettings& inOutWarp) {
    if (!impl_->editMode || cornerIndex < 0 || cornerIndex >= 4) {
        return;
    }
    const float w = std::max(1.0f, viewportDip.x);
    const float h = std::max(1.0f, viewportDip.y);
    const float nx = std::clamp(pointDip.x / w, 0.0f, 1.0f);
    const float ny = std::clamp(pointDip.y / h, 0.0f, 1.0f);

    inOutWarp.quad[static_cast<std::size_t>(cornerIndex)] = core::Vec2{nx, ny};
    inOutWarp.enabled = true;
    impl_->activeCorner = cornerIndex;
    impl_->dragging = true;
}

void PerspectiveWarp::EndCornerDrag() noexcept {
    impl_->dragging = false;
    impl_->activeCorner = -1;
}

WarpHudButton PerspectiveWarp::HitTestHudButton(
    core::Vec2 pointDip,
    core::Vec2 viewportDip,
    const core::WarpSettings& warp) const {
    if (!impl_->editMode) {
        return WarpHudButton::None;
    }
    const core::RectF pill = ComputePillRect(viewportDip, warp);
    if (pointDip.x < pill.x || pointDip.x > pill.x + pill.width ||
        pointDip.y < pill.y || pointDip.y > pill.y + pill.height) {
        return WarpHudButton::None;
    }
    const float relX = (pointDip.x - pill.x) / std::max(1.0f, pill.width);
    const int idx = std::clamp(static_cast<int>(relX * 4.0f), 0, 3);
    return static_cast<WarpHudButton>(idx);
}

void PerspectiveWarp::ResetFlat(core::WarpSettings& inOutWarp) {
    inOutWarp.quad = core::Quad2D{
        core::Vec2{0.0f, 0.0f},
        core::Vec2{1.0f, 0.0f},
        core::Vec2{1.0f, 1.0f},
        core::Vec2{0.0f, 1.0f}
    };
    inOutWarp.yawDeg = 0.0f;
    inOutWarp.pitchDeg = 0.0f;
    inOutWarp.rollDeg = 0.0f;
    inOutWarp.enabled = false;
}

void PerspectiveWarp::SnapEdges(core::WarpSettings& inOutWarp) {
    for (auto& pt : inOutWarp.quad) {
        if (pt.x < kEdgeSnapThreshold) pt.x = 0.0f;
        else if (pt.x > 1.0f - kEdgeSnapThreshold) pt.x = 1.0f;

        if (pt.y < kEdgeSnapThreshold) pt.y = 0.0f;
        else if (pt.y > 1.0f - kEdgeSnapThreshold) pt.y = 1.0f;
    }

    // Align nearly horizontal top/bottom edges and nearly vertical left/right edges.
    if (std::abs(inOutWarp.quad[0].y - inOutWarp.quad[1].y) < kEdgeSnapThreshold) {
        const float avg = (inOutWarp.quad[0].y + inOutWarp.quad[1].y) * 0.5f;
        inOutWarp.quad[0].y = avg;
        inOutWarp.quad[1].y = avg;
    }
    if (std::abs(inOutWarp.quad[2].y - inOutWarp.quad[3].y) < kEdgeSnapThreshold) {
        const float avg = (inOutWarp.quad[2].y + inOutWarp.quad[3].y) * 0.5f;
        inOutWarp.quad[2].y = avg;
        inOutWarp.quad[3].y = avg;
    }
    if (std::abs(inOutWarp.quad[0].x - inOutWarp.quad[3].x) < kEdgeSnapThreshold) {
        const float avg = (inOutWarp.quad[0].x + inOutWarp.quad[3].x) * 0.5f;
        inOutWarp.quad[0].x = avg;
        inOutWarp.quad[3].x = avg;
    }
    if (std::abs(inOutWarp.quad[1].x - inOutWarp.quad[2].x) < kEdgeSnapThreshold) {
        const float avg = (inOutWarp.quad[1].x + inOutWarp.quad[2].x) * 0.5f;
        inOutWarp.quad[1].x = avg;
        inOutWarp.quad[2].x = avg;
    }
}

bool PerspectiveWarp::ShouldApplyWarp(const core::WarpSettings& warp, bool editMode) noexcept {
    if (editMode) {
        return true;
    }
    if (!warp.enabled) {
        return false;
    }
    const bool hasAngles =
        std::abs(warp.yawDeg) > 0.01f ||
        std::abs(warp.pitchDeg) > 0.01f ||
        std::abs(warp.rollDeg) > 0.01f;
    return hasAngles || !IsQuadFlat(warp.quad);
}

bool PerspectiveWarp::BeginSceneCapture(ID2D1DeviceContext* ctx, core::Vec2 viewportDip) {
    if (!ctx || impl_->capturingScene) {
        return false;
    }

    ComPtr<ID2D1CommandList> cmdList;
    HRESULT hr = ctx->CreateCommandList(cmdList.GetAddressOf());
    if (FAILED(hr) || !cmdList) {
        return false;
    }

    ctx->GetTarget(impl_->savedTarget.ReleaseAndGetAddressOf());
    ctx->GetTransform(&impl_->savedTransform);

    impl_->sceneCommandList = std::move(cmdList);
    ctx->SetTarget(impl_->sceneCommandList.Get());
    ctx->BeginDraw();
    ctx->SetTransform(D2D1::Matrix3x2F::Identity());
    ctx->PushAxisAlignedClip(
        D2D1::RectF(0.0f, 0.0f, std::max(1.0f, viewportDip.x), std::max(1.0f, viewportDip.y)),
        D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    impl_->capturingScene = true;
    return true;
}

void PerspectiveWarp::EndSceneCapture(ID2D1DeviceContext* ctx) {
    if (!ctx || !impl_->capturingScene) {
        return;
    }
    ctx->PopAxisAlignedClip();
    const HRESULT hr = ctx->EndDraw();
    ctx->SetTransform(impl_->savedTransform);
    ctx->SetTarget(impl_->savedTarget.Get());
    impl_->savedTarget.Reset();
    impl_->capturingScene = false;

    if (FAILED(hr) || !impl_->sceneCommandList || FAILED(impl_->sceneCommandList->Close())) {
        impl_->sceneCommandList.Reset();
    }
}

void PerspectiveWarp::DrawWarpedScene(
    ID2D1DeviceContext* ctx,
    core::Vec2 viewportDip,
    const core::WarpSettings& warp) {
    if (!ctx || !impl_->sceneCommandList) {
        return;
    }
    if (!impl_->EnsureEffects(ctx)) {
        ctx->DrawImage(impl_->sceneCommandList.Get());
        return;
    }

    const core::Quad2D effectiveQuad = ComputeEffectiveQuadDip(viewportDip, warp);
    const Mat3 homography = ComputeRectToQuadHomography(viewportDip.x, viewportDip.y, effectiveQuad);
    const D2D1_MATRIX_4X4_F matrix4x4 = EmbedHomography4x4(homography);

    impl_->transform3DEffect->SetInput(0, impl_->sceneCommandList.Get());
    impl_->transform3DEffect->SetValue(
        D2D1_3DTRANSFORM_PROP_INTERPOLATION_MODE,
        D2D1_3DTRANSFORM_INTERPOLATION_MODE_ANISOTROPIC);
    impl_->transform3DEffect->SetValue(
        D2D1_3DTRANSFORM_PROP_BORDER_MODE,
        D2D1_BORDER_MODE_SOFT);
    impl_->transform3DEffect->SetValue(
        D2D1_3DTRANSFORM_PROP_TRANSFORM_MATRIX,
        matrix4x4);

    // Safe-bounds clipping strictly inside the warped quad geometry.
    ComPtr<ID2D1Factory> factory;
    ctx->GetFactory(factory.GetAddressOf());
    ComPtr<ID2D1PathGeometry> quadClip;
    if (factory && SUCCEEDED(factory->CreatePathGeometry(quadClip.GetAddressOf()))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(quadClip->Open(sink.GetAddressOf()))) {
            sink->BeginFigure(
                D2D1::Point2F(effectiveQuad[0].x, effectiveQuad[0].y),
                D2D1_FIGURE_BEGIN_FILLED);
            const D2D1_POINT_2F pts[3] = {
                D2D1::Point2F(effectiveQuad[1].x, effectiveQuad[1].y),
                D2D1::Point2F(effectiveQuad[2].x, effectiveQuad[2].y),
                D2D1::Point2F(effectiveQuad[3].x, effectiveQuad[3].y)
            };
            sink->AddLines(pts, 3);
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();

            ctx->PushLayer(
                D2D1::LayerParameters1(D2D1::InfiniteRect(), quadClip.Get()),
                nullptr);
            ctx->DrawImage(impl_->transform3DEffect.Get());
            ctx->PopLayer();
            return;
        }
    }

    ctx->DrawImage(impl_->transform3DEffect.Get());
}

void PerspectiveWarp::DrawAlignmentHud(
    ID2D1DeviceContext* ctx,
    core::Vec2 viewportDip,
    const core::WarpSettings& warp,
    const core::ColorRgba& accentColor) {
    if (!ctx || !impl_->editMode || !impl_->EnsureEffects(ctx)) {
        return;
    }
    impl_->EnsureHudTextFormat();

    const float w = std::max(1.0f, viewportDip.x);
    const float h = std::max(1.0f, viewportDip.y);
    const core::Quad2D quadDip{
        core::Vec2{warp.quad[0].x * w, warp.quad[0].y * h},
        core::Vec2{warp.quad[1].x * w, warp.quad[1].y * h},
        core::Vec2{warp.quad[2].x * w, warp.quad[2].y * h},
        core::Vec2{warp.quad[3].x * w, warp.quad[3].y * h}
    };
    const Mat3 gridHomography = ComputeRectToQuadHomography(w, h, quadDip);

    // 1. Subtle projective alignment grid (4x4 subdivisions).
    impl_->hudBrush->SetColor(D2D1::ColorF(
        std::clamp(accentColor.r, 0.0f, 1.0f),
        std::clamp(accentColor.g, 0.0f, 1.0f),
        std::clamp(accentColor.b, 0.0f, 1.0f),
        0.26f));
    for (int i = 1; i < 4; ++i) {
        const float t = static_cast<float>(i) * 0.25f;
        const core::Vec2 hStart = ProjectPoint(gridHomography, 0.0f, h * t);
        const core::Vec2 hEnd = ProjectPoint(gridHomography, w, h * t);
        ctx->DrawLine(D2D1::Point2F(hStart.x, hStart.y), D2D1::Point2F(hEnd.x, hEnd.y), impl_->hudBrush.Get(), 1.0f);

        const core::Vec2 vStart = ProjectPoint(gridHomography, w * t, 0.0f);
        const core::Vec2 vEnd = ProjectPoint(gridHomography, w * t, h);
        ctx->DrawLine(D2D1::Point2F(vStart.x, vStart.y), D2D1::Point2F(vEnd.x, vEnd.y), impl_->hudBrush.Get(), 1.0f);
    }

    // 2. Glowing wireframe quad border.
    impl_->hudBrush->SetColor(D2D1::ColorF(
        std::clamp(accentColor.r, 0.0f, 1.0f),
        std::clamp(accentColor.g, 0.0f, 1.0f),
        std::clamp(accentColor.b, 0.0f, 1.0f),
        0.35f));
    for (int i = 0; i < 4; ++i) {
        const auto& a = quadDip[static_cast<std::size_t>(i)];
        const auto& b = quadDip[static_cast<std::size_t>((i + 1) % 4)];
        ctx->DrawLine(D2D1::Point2F(a.x, a.y), D2D1::Point2F(b.x, b.y), impl_->hudBrush.Get(), 4.5f);
    }

    impl_->hudBrush->SetColor(D2D1::ColorF(
        std::clamp(accentColor.r, 0.0f, 1.0f),
        std::clamp(accentColor.g, 0.0f, 1.0f),
        std::clamp(accentColor.b, 0.0f, 1.0f),
        0.95f));
    for (int i = 0; i < 4; ++i) {
        const auto& a = quadDip[static_cast<std::size_t>(i)];
        const auto& b = quadDip[static_cast<std::size_t>((i + 1) % 4)];
        ctx->DrawLine(D2D1::Point2F(a.x, a.y), D2D1::Point2F(b.x, b.y), impl_->hudBrush.Get(), 1.5f);
    }

    // 3. Four draggable corner handles.
    for (int i = 0; i < 4; ++i) {
        const auto& pt = quadDip[static_cast<std::size_t>(i)];
        const bool isActive = (impl_->activeCorner == i);
        const float r = isActive ? 9.0f : 7.0f;

        impl_->hudBrush->SetColor(D2D1::ColorF(
            std::clamp(accentColor.r, 0.0f, 1.0f),
            std::clamp(accentColor.g, 0.0f, 1.0f),
            std::clamp(accentColor.b, 0.0f, 1.0f),
            0.35f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pt.x, pt.y), r + 4.0f, r + 4.0f), impl_->hudBrush.Get());

        impl_->hudBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pt.x, pt.y), r, r), impl_->hudBrush.Get());

        impl_->hudBrush->SetColor(D2D1::ColorF(
            std::clamp(accentColor.r, 0.0f, 1.0f),
            std::clamp(accentColor.g, 0.0f, 1.0f),
            std::clamp(accentColor.b, 0.0f, 1.0f),
            1.0f));
        ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(pt.x, pt.y), r, r), impl_->hudBrush.Get(), 2.0f);
    }

    // 4. Compact floating pill: Reset Flat | Snap Edges | Cancel | Done.
    const core::RectF pill = ComputePillRect(viewportDip, warp);
    const D2D1_ROUNDED_RECT pillRect = D2D1::RoundedRect(
        D2D1::RectF(pill.x, pill.y, pill.x + pill.width, pill.y + pill.height),
        pill.height * 0.5f,
        pill.height * 0.5f);

    impl_->hudBrush->SetColor(D2D1::ColorF(0.10f, 0.11f, 0.14f, 0.90f));
    ctx->FillRoundedRectangle(pillRect, impl_->hudBrush.Get());

    impl_->hudBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f));
    ctx->DrawRoundedRectangle(pillRect, impl_->hudBrush.Get(), 1.0f);

    const float segW = pill.width / 4.0f;
    static constexpr const wchar_t* kLabels[4] = {
        L"Reset Flat",
        L"Snap Edges",
        L"Cancel",
        L"Done"
    };

    for (int i = 0; i < 4; ++i) {
        const float segX = pill.x + static_cast<float>(i) * segW;
        if (i > 0) {
            impl_->hudBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
            ctx->DrawLine(
                D2D1::Point2F(segX, pill.y + 6.0f),
                D2D1::Point2F(segX, pill.y + pill.height - 6.0f),
                impl_->hudBrush.Get(),
                1.0f);
        }

        if (i == 3) {
            // Subtle accent highlight for Done pill segment.
            impl_->hudBrush->SetColor(D2D1::ColorF(
                std::clamp(accentColor.r, 0.0f, 1.0f),
                std::clamp(accentColor.g, 0.0f, 1.0f),
                std::clamp(accentColor.b, 0.0f, 1.0f),
                0.24f));
            ctx->FillRoundedRectangle(
                D2D1::RoundedRect(
                    D2D1::RectF(segX + 2.0f, pill.y + 2.0f, segX + segW - 2.0f, pill.y + pill.height - 2.0f),
                    (pill.height - 4.0f) * 0.5f,
                    (pill.height - 4.0f) * 0.5f),
                impl_->hudBrush.Get());
        }

        if (impl_->hudLabelFormat) {
            impl_->hudBrush->SetColor(i == 3
                ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f)
                : D2D1::ColorF(0.92f, 0.94f, 0.98f, 0.88f));
            ctx->DrawText(
                kLabels[i],
                static_cast<UINT32>(wcslen(kLabels[i])),
                impl_->hudLabelFormat.Get(),
                D2D1::RectF(segX, pill.y, segX + segW, pill.y + pill.height),
                impl_->hudBrush.Get());
        }
    }
}

} // namespace lyrx::render
