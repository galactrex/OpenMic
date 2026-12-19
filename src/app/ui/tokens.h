#pragma once
// Design tokens of concept B ("Voiceprint"), copied from the :root block and cmap() of
// design/concepts/b-voiceprint.html. Lengths are DIPs (CSS px at 100 % scaling). Change a value
// here only together with the concept, so the app and the approved still keep the same numbers.
#include <array>
#include <cstdint>

namespace om::ui {

// Colours as 0xRRGGBB.
inline constexpr std::uint32_t kInk = 0x0A1226;
inline constexpr std::uint32_t kInk2 = 0x0F1A35;
inline constexpr std::uint32_t kInk3 = 0x142E70;  // the background's glow at the bottom edge
inline constexpr std::uint32_t kLine = 0x1B2850;
inline constexpr std::uint32_t kEdge = 0x33447A;
inline constexpr std::uint32_t kKnobHi = 0x2A3A6E;
inline constexpr std::uint32_t kKnobLo = 0x16224A;
inline constexpr std::uint32_t kPearl = 0xEEF1F6;
inline constexpr std::uint32_t kMist = 0xA9B3CC;
inline constexpr std::uint32_t kDim = 0x7D89A9;
inline constexpr std::uint32_t kUnlit = 0x56669A;
// The one accent: what is live or chosen (power, the heard side, the active band, gain reduction).
inline constexpr std::uint32_t kAccent = 0xA9C9FF;

// Not in concept B, which draws no hover states: Windows 11's own close-caption red, so the close
// cap answers the pointer the way every native close button does. Used only by the title bar.
inline constexpr std::uint32_t kCaptionCloseHot = 0xC42B1C;

// The voice menu, from design/concepts/picker.html (option 1, the owner's pick): the panel, its
// lit row and the colour of its layered shadow.
inline constexpr std::uint32_t kMenu = 0x111D3D;
inline constexpr std::uint32_t kMenuHot = 0x1A2A55;
inline constexpr std::uint32_t kShadow = 0x030817;
// Not in concept B: the one warning colour, for an action that removes something (Uninstall, Take
// it off) and a field's error line. A soft rose of low chroma, so it reads on the ink without glaring.
inline constexpr std::uint32_t kDanger = 0xF0A8A8;

// Spacing, 4 px base.
inline constexpr float kS1 = 4.f;
inline constexpr float kS2 = 8.f;
inline constexpr float kS3 = 12.f;
inline constexpr float kS4 = 16.f;
inline constexpr float kS5 = 24.f;
inline constexpr float kS6 = 32.f;
inline constexpr float kS7 = 40.f;
inline constexpr float kS8 = 48.f;

// Type scale.
inline constexpr float kTxs = 12.f;
inline constexpr float kTsm = 13.f;
inline constexpr float kTmd = 15.f;
inline constexpr float kTlg = 24.f;
inline constexpr float kTxl = 32.f;
inline constexpr float kT2xl = 46.f;

// Fixed rows and columns of the window grid.
inline constexpr float kRail = 34.f;
inline constexpr float kTop = 64.f;
inline constexpr float kChain = 176.f;
inline constexpr float kMeters = 64.f;

// Voiceprint colour map: ink -> cobalt -> ice -> pearl -> the accent (loudest).
struct CmapStop {
    float t;
    std::uint8_t r, g, b;
};
inline constexpr std::array<CmapStop, 6> kCmapStops{{
    {0.00f, 10, 18, 38},
    {0.28f, 24, 48, 120},
    {0.50f, 58, 104, 196},
    {0.70f, 150, 186, 230},
    {0.86f, 232, 236, 242},
    {1.00f, 169, 201, 255},
}};

struct Rgb {
    float r, g, b;  // 0..255, unrounded like the HTML's channel values
};

// Same interpolation as the HTML's cmap(t). NaN maps to the quietest colour: the HTML would
// return the loudest colour (every comparison with NaN fails), which would paint a bad sample as the loudest.
constexpr Rgb cmap(float t) {
    if (!(t > 0.f)) t = 0.f;
    if (t > 1.f) t = 1.f;
    for (std::size_t i = 1; i < kCmapStops.size(); ++i) {
        if (t <= kCmapStops[i].t) {
            const CmapStop& a = kCmapStops[i - 1];
            const CmapStop& b = kCmapStops[i];
            const float u = (t - a.t) / (b.t - a.t);
            return {a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u};
        }
    }
    const CmapStop& last = kCmapStops.back();
    return {float(last.r), float(last.g), float(last.b)};
}

}  // namespace om::ui
