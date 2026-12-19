#include "app/ui/meters.h"

#include "app/ui/draw_util.h"
#include "app/ui/tokens.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace om::ui {

namespace {

// drawMeter(): top = 8, bot = H - 26, dbMin = -48; a 10 px track centred in the canvas.
constexpr float kTrackTop = 8.f, kBottomPad = 26.f, kDbMin = -48.f;
constexpr float kTrackW = 10.f, kTickW = 14.f, kTickH = 2.f;
constexpr float kLabelPad = 8.f;  // label baseline at H - 8
// The fill gradient's literals in drawMeter(): '#24407F' at the floor, '#9DB8E6' at 0.7.
constexpr std::uint32_t kFillLow = 0x24407F, kFillMid = 0x9DB8E6;

// Canvas roundRect() shrinks the radius when a side is shorter than two radii.
D2D1_ROUNDED_RECT capsule(float x, float y, float w, float h, float r) {
    const float rr = std::max(0.f, std::min({r, w / 2.f, h / 2.f}));
    return {{x, y, x + w, y + h}, rr, rr};
}

}  // namespace

void drawMeter(Gfx& gfx, const Rect& rect, std::wstring_view label, float rmsDb, float peakDb) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const float W = rect.w, H = rect.h;
    const float top = kTrackTop, bot = H - kBottomPad;
    if (bot <= top) return;
    D2D1_MATRIX_3X2_F base{};
    dc->GetTransform(&base);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(rect.x, rect.y) * base);

    auto Y = [&](float d) { return top + (bot - top) * (d / kDbMin); };
    const float x = W / 2.f - kTrackW / 2.f;
    dc->FillRoundedRectangle(capsule(x, top, kTrackW, bot - top, kTrackW / 2.f), gfx.brush(kInk2));

    // The gradient spans the whole track, so the fill's top colour says how loud it is.
    const GradientStop stops[] = {{0.f, kFillLow, 1.f}, {0.7f, kFillMid, 1.f}, {1.f, kAccent, 1.f}};
    // Levels outside -48..0 dB stay on the track instead of drawing past its ends.
    const float rmsY = std::clamp(Y(rmsDb), top, bot);
    if (auto fill = linearGradient(gfx, {0.f, bot}, {0.f, top}, stops, UINT32(std::size(stops))))
        dc->FillRoundedRectangle(capsule(x, rmsY, kTrackW, bot - rmsY, kTrackW / 2.f), fill.Get());

    // A peak below the scale has nothing to mark: no tick resting on the floor in silence.
    if (peakDb > kDbMin) {
        const float peakY = std::floor(std::clamp(Y(peakDb), top, bot) + 0.5f);
        const D2D1_RECT_F tick{W / 2.f - kTickW / 2.f, peakY, W / 2.f + kTickW / 2.f, peakY + kTickH};
        dc->FillRectangle(&tick, gfx.brush(kPearl));
    }

    drawText(gfx, {TextStyle::MeterLabel, kMist}, label, W / 2.f, H - kLabelPad, Align::Center);
    dc->SetTransform(base);
}

}  // namespace om::ui
