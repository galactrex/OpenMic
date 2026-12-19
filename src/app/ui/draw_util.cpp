#include "app/ui/draw_util.h"

#include "app/ui/layout.h"

#include <cmath>
#include <cstdio>
#include <vector>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kNoWrapWidth = 100000.f;
constexpr wchar_t kMinus = 0x2212;

}  // namespace

std::wstring fixedNum(double v, int decimals) {
    // printf rounds the exact binary value like toFixed does, for the magnitudes the UI shows.
    wchar_t buf[64];
    std::swprintf(buf, 64, L"%.*f", decimals, v);
    return buf;
}

float textWidth(Gfx& gfx, const TextRun& run, std::wstring_view text) {
    auto layout = gfx.layout(run.style, text, kNoWrapWidth, kNoWrapWidth, run.sizeDip);
    if (!layout) return 0.f;
    DWRITE_TEXT_METRICS m{};
    if (FAILED(layout->GetMetrics(&m))) return 0.f;
    return m.widthIncludingTrailingWhitespace;
}

float drawText(Gfx& gfx, const TextRun& run, std::wstring_view text, float x, float baseline, Align align) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || text.empty()) return 0.f;
    auto layout = gfx.layout(run.style, text, kNoWrapWidth, kNoWrapWidth, run.sizeDip);
    if (!layout) return 0.f;
    DWRITE_TEXT_METRICS m{};
    DWRITE_LINE_METRICS line{};
    UINT32 lines = 0;
    if (FAILED(layout->GetMetrics(&m)) || FAILED(layout->GetLineMetrics(&line, 1, &lines)) || lines != 1) return 0.f;
    const float w = m.widthIncludingTrailingWhitespace;
    float left = x;
    if (align == Align::Center) left = x - w / 2.f;
    if (align == Align::Right) left = x - w;
    dc->DrawTextLayout({left, baseline - line.baseline}, layout.Get(), gfx.brush(run.color, run.alpha));
    return w;
}

float middleBaseline(float y, float sizeDip) {
    // The em box scaled to the font size: ascent share size * A / (A + D), descent the rest.
    const float emAscent = sizeDip * kFontAscentEm / (kFontAscentEm + kFontDescentEm);
    const float emDescent = sizeDip - emAscent;
    return y + (emAscent - emDescent) / 2.f;
}

std::wstring signedNum(double d, int decimals) {
    // The sign follows the shown digits: a value that rounds to zero is "0.0", never "-0.0".
    const std::wstring digits = fixedNum(std::fabs(d), decimals);
    const bool zero = digits.find_first_not_of(L"0.") == std::wstring::npos;
    std::wstring s;
    if (d < 0 && !zero) s += kMinus;
    if (d > 0 && !zero) s += L'+';
    return s + digits;
}

std::wstring fmtHz(double f) {
    if (f >= 1000.0) {
        // (Math.round(f / 100) / 10).toString().replace(/\.0$/, '')
        const double k = std::floor(f / 100.0 + 0.5) / 10.0;
        std::wstring s = fixedNum(k, 1);
        if (s.size() > 2 && s.compare(s.size() - 2, 2, L".0") == 0) s.resize(s.size() - 2);
        return s + L" kHz";
    }
    return fixedNum(std::floor(f + 0.5), 0) + L" Hz";
}

std::wstring fmtDb(double d) { return signedNum(d, 1) + L" dB"; }

std::wstring shortNum(double v) {
    // Parameters are stored as float; three decimals undo the float step and trailing zeros go,
    // as JavaScript prints 0.9 or 2 rather than 0.900 or 2.000.
    std::wstring s = fixedNum(v, 3);
    while (!s.empty() && s.back() == L'0') s.pop_back();
    if (!s.empty() && s.back() == L'.') s.pop_back();
    if (s == L"-0") s = L"0";
    if (!s.empty() && s[0] == L'-') s[0] = kMinus;
    return s;
}

ComPtr<ID2D1StrokeStyle1> strokeStyle(Gfx& gfx, D2D1_CAP_STYLE cap, float miterLimit, const float* dashes,
                                      UINT32 dashCount) {
    ComPtr<ID2D1StrokeStyle1> style;
    if (!gfx.d2d()) return style;
    D2D1_STROKE_STYLE_PROPERTIES1 p{};
    p.startCap = p.endCap = cap;
    p.dashCap = D2D1_CAP_STYLE_FLAT;
    p.lineJoin = D2D1_LINE_JOIN_MITER_OR_BEVEL;
    p.miterLimit = miterLimit;
    p.dashStyle = dashes ? D2D1_DASH_STYLE_CUSTOM : D2D1_DASH_STYLE_SOLID;
    p.dashOffset = 0.f;
    p.transformType = D2D1_STROKE_TRANSFORM_TYPE_NORMAL;
    if (FAILED(gfx.d2d()->CreateStrokeStyle(p, dashes, dashes ? dashCount : 0, &style))) style.Reset();
    return style;
}

namespace {

ComPtr<ID2D1GradientStopCollection> stopCollection(Gfx& gfx, const GradientStop* stops, UINT32 count) {
    ComPtr<ID2D1GradientStopCollection> coll;
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || !stops || count == 0) return coll;
    std::vector<D2D1_GRADIENT_STOP> d(count);
    for (UINT32 i = 0; i < count; ++i) d[i] = {stops[i].offset, color(stops[i].rgb, stops[i].alpha)};
    // Gamma 2.2 interpolates the stored (sRGB) values, which is what Chrome does for CSS and canvas.
    if (FAILED(dc->CreateGradientStopCollection(d.data(), count, D2D1_GAMMA_2_2, D2D1_EXTEND_MODE_CLAMP, &coll)))
        coll.Reset();
    return coll;
}

}  // namespace

ComPtr<ID2D1LinearGradientBrush> linearGradient(Gfx& gfx, D2D1_POINT_2F p0, D2D1_POINT_2F p1, const GradientStop* stops,
                                                UINT32 count) {
    ComPtr<ID2D1LinearGradientBrush> brush;
    auto coll = stopCollection(gfx, stops, count);
    if (coll && FAILED(gfx.dc()->CreateLinearGradientBrush({p0, p1}, coll.Get(), &brush))) brush.Reset();
    return brush;
}

ComPtr<ID2D1RadialGradientBrush> radialGradient(Gfx& gfx, D2D1_POINT_2F center, float rx, float ry,
                                                const GradientStop* stops, UINT32 count) {
    ComPtr<ID2D1RadialGradientBrush> brush;
    auto coll = stopCollection(gfx, stops, count);
    if (coll && FAILED(gfx.dc()->CreateRadialGradientBrush({center, {0.f, 0.f}, rx, ry}, coll.Get(), &brush)))
        brush.Reset();
    return brush;
}

}  // namespace om::ui
