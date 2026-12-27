#pragma once
// Window layout, following the CSS of design/concepts/bottom.html (look 2):
//   .app   grid rows: var(--rail) var(--top) minmax(0, 1fr) var(--chain)
//   .top / .field / .chain side margins var(--s7)
//   .field grid columns: 1fr var(--meters), gap var(--s6); .meters two columns, gap var(--s2)
//   .bottom six equal columns, 28 apart, each a 134 tall picture over its name and value
// Everything is in DIPs (CSS px). Only boxes are computed here; what goes inside a box that depends
// on measured text (the top row) is placed by the code that draws it.
#include <array>

namespace om::ui {

struct Rect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
};

// Commissioner's vertical metrics (typo == hhea, units per em 2000, line gap 0). Pinned by the
// UI tests against the embedded font, so a font update that changes them fails loudly.
inline constexpr float kFontAscentEm = 2034.f / 2000.f;
inline constexpr float kFontDescentEm = 412.f / 2000.f;

// A line box with line-height: normal. Chrome rounds the font's ascent and descent to whole device
// pixels (zoom-for-DSF lays out in device pixels), so a 46 px line is 47 + 9 = 56 px at scale 1.
struct LineBox {
    float ascent, descent;
    float height() const { return ascent + descent; }
};
LineBox lineBox(float sizeDip, float scale);

inline constexpr int kStageCount = 6;

struct Layout {
    float width = 0, height = 0, scale = 1;
    Rect titlebar;      // the rail
    Rect top;           // the 64 DIP row: wordmark, mic, voice, A/B, power (side padding included)
    Rect field;         // .field box (margins removed)
    Rect print;         // the voiceprint canvas
    Rect meterIn, meterOut;  // the two meter canvases (.meters padding-bottom removed)
    Rect chain;         // the bottom row
    std::array<Rect, kStageCount> stages;  // each stage's column, the whole height of the row
    std::array<Rect, kStageCount> faces;   // each stage's picture
};

// scale is the device pixel ratio the window is drawn at; it only changes line-box rounding.
Layout computeLayout(float wDip, float hDip, float scale = 1.f);

// The text under a stage's picture: its name and value on one baseline, then the small line.
struct StageRows {
    float nameBaseline, subBaseline;
    float bottom;  // of the small line
};
StageRows stageRows(const Rect& face, float scale);

}  // namespace om::ui
