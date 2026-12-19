#include "app/ui/marks.h"

#include "app/ui/draw_util.h"
#include "app/ui/gltx_mark_data.h"

#include <d2d1_1helper.h>

#include <algorithm>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

// om.js, in its 100 x 100 viewBox.
constexpr float kRingR = 39.f, kRingW = 6.6f;
constexpr float kStemW = 9.4f, kLeftStem = 28.4f, kRightStem = 62.2f;
constexpr float kDiagW = 7.2f, kDiagMiter = 8.f;
constexpr float kPeakY = 29.5f;  // the flat cut across both peaks
constexpr float kLegEndR = 30.2f;  // "cut": the legs end on this circle, an even gap inside the ring

template <std::size_t N>
void addFigure(ID2D1GeometrySink* sink, const std::array<gltx::Pt, N>& pts) {
    sink->BeginFigure({pts[0].x, pts[0].y}, D2D1_FIGURE_BEGIN_FILLED);
    for (std::size_t i = 1; i < N; ++i) sink->AddLine({pts[i].x, pts[i].y});
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
}

}  // namespace

void drawOmMark(Gfx& gfx, float x, float y, float size, std::uint32_t rgb) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || !gfx.d2d() || size <= 0.f) return;
    ComPtr<ID2D1EllipseGeometry> legEnds;
    ComPtr<ID2D1PathGeometry> diag;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(gfx.d2d()->CreateEllipseGeometry({{50.f, 50.f}, kLegEndR, kLegEndR}, &legEnds)) ||
        FAILED(gfx.d2d()->CreatePathGeometry(&diag)) || FAILED(diag->Open(&sink)))
        return;
    sink->BeginFigure({33.1f, 22.f}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine({50.f, 52.6f});
    sink->AddLine({66.9f, 22.f});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;
    auto miter = strokeStyle(gfx, D2D1_CAP_STYLE_FLAT, kDiagMiter);

    D2D1_MATRIX_3X2_F base{};
    dc->GetTransform(&base);
    const float u = size / 100.f;
    // Strokes scale with the transform (D2D1_STROKE_TRANSFORM_TYPE_NORMAL), so every width stays in viewBox units.
    dc->SetTransform(D2D1::Matrix3x2F::Scale(u, u) * D2D1::Matrix3x2F::Translation(x, y) * base);
    ID2D1SolidColorBrush* ink = gfx.brush(rgb);
    dc->DrawEllipse({{50.f, 50.f}, kRingR, kRingR}, ink, kRingW);

    dc->PushAxisAlignedClip({0.f, kPeakY, 100.f, 100.f}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), legEnds.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE), nullptr);
    const D2D1_RECT_F stems[] = {{kLeftStem, 20.f, kLeftStem + kStemW, 100.f}, {kRightStem, 20.f, kRightStem + kStemW, 100.f}};
    for (const D2D1_RECT_F& r : stems) dc->FillRectangle(&r, ink);
    dc->DrawGeometry(diag.Get(), ink, kDiagW, miter.Get());
    dc->PopLayer();
    dc->PopAxisAlignedClip();
    dc->SetTransform(base);
}

void drawGltxMark(Gfx& gfx, float x, float y, float size, std::uint32_t rgb, float alpha) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || !gfx.d2d() || size <= 0.f) return;
    // Built per call: 98 points, far cheaper than the frame's text, and no cache to keep in step
    // with device or factory loss.
    ComPtr<ID2D1PathGeometry> mark;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(gfx.d2d()->CreatePathGeometry(&mark)) || FAILED(mark->Open(&sink))) return;
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);  // fill-rule="evenodd"
    addFigure(sink.Get(), gltx::kFigure0);
    addFigure(sink.Get(), gltx::kFigure1);
    addFigure(sink.Get(), gltx::kFigure2);
    addFigure(sink.Get(), gltx::kFigure3);
    if (FAILED(sink->Close())) return;

    const float s = size / std::max(gltx::kViewW, gltx::kViewH);
    const float ox = x + (size - gltx::kViewW * s) / 2.f, oy = y + (size - gltx::kViewH * s) / 2.f;
    D2D1_MATRIX_3X2_F base{};
    dc->GetTransform(&base);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(-gltx::kViewX, -gltx::kViewY) * D2D1::Matrix3x2F::Scale(s, s) *
                     D2D1::Matrix3x2F::Translation(ox, oy) * base);
    dc->FillGeometry(mark.Get(), gfx.brush(rgb, alpha));
    dc->SetTransform(base);
}

}  // namespace om::ui
