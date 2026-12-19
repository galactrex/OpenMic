#pragma once
// Small drawing helpers shared by the concept B screen parts: text placed by its baseline (how
// CSS and canvas position text), canvas-style number formatting, and stroke styles.
#include "app/ui/gfx.h"
#include "app/ui/text_style.h"

#include <d2d1_1.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <string_view>

namespace om::ui {

enum class Align { Left, Center, Right };

struct TextRun {
    TextStyle style = TextStyle::Axis;
    std::uint32_t color = 0;  // 0xRRGGBB
    float alpha = 1.f;
    float sizeDip = 0.f;      // 0 = the style's size
};

// Width of one line in the style (letter-spacing included, as Chrome counts it). 0 on failure.
float textWidth(Gfx&, const TextRun&, std::wstring_view text);

// Draws one line with its alphabetic baseline at `baseline`; x is the left edge, the centre or
// the right edge depending on align. Returns the drawn width (0 if the layout failed).
float drawText(Gfx&, const TextRun&, std::wstring_view text, float x, float baseline, Align align = Align::Left);

// Canvas textBaseline = 'middle': the baseline that puts the middle of the em box at y. Chrome
// normalises the font's ascent and descent to one em (12 px Commissioner: about 4 px above the
// baseline), measured against Chrome's own render of the concept.
float middleBaseline(float y, float sizeDip);

// Number text as concept B writes it, with U+2212 for minus:
//   fixedNum(v, k)   v.toFixed(k)
//   signedNum(d, k)  num() in b-voiceprint.html: sign (none for 0), |d| with k decimals
//   fmtHz(f)         OM.fmtHz: "80 Hz", "3.2 kHz", "1 kHz"
//   fmtDb(d)         OM.fmtDb: "+2.5 dB", "−1.0 dB", "0.0 dB"
//   shortNum(v)      a JavaScript number's default text for the few decimals the UI uses (Q 0.9)
std::wstring fixedNum(double v, int decimals);
std::wstring signedNum(double d, int decimals);
std::wstring fmtHz(double f);
std::wstring fmtDb(double d);
std::wstring shortNum(double v);

// Stroke styles matching the canvas and SVG defaults the concept relies on.
//   join: canvas 'miter' (limit 10) and SVG 'miter' (limit 4) both fall back to bevel past the limit.
Microsoft::WRL::ComPtr<ID2D1StrokeStyle1> strokeStyle(Gfx&, D2D1_CAP_STYLE cap, float miterLimit,
                                                      const float* dashes = nullptr, UINT32 dashCount = 0);

// A linear gradient brush from p0 to p1 with (offset, colour, alpha) stops, interpolated in
// gamma space like Chrome's canvas and CSS gradients.
struct GradientStop {
    float offset;
    std::uint32_t rgb;
    float alpha;
};
Microsoft::WRL::ComPtr<ID2D1LinearGradientBrush> linearGradient(Gfx&, D2D1_POINT_2F p0, D2D1_POINT_2F p1,
                                                                const GradientStop* stops, UINT32 count);
Microsoft::WRL::ComPtr<ID2D1RadialGradientBrush> radialGradient(Gfx&, D2D1_POINT_2F center, float rx, float ry,
                                                                const GradientStop* stops, UINT32 count);

}  // namespace om::ui
