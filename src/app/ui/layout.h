#pragma once
// Window layout of concept B, following the CSS of design/concepts/b-voiceprint.html:
//   .app   grid rows: var(--rail) var(--top) minmax(0, 1fr) var(--chain)
//   .top / .field / .chain side margins var(--s7)
//   .field grid columns: 1fr var(--meters), gap var(--s6); .meters two columns, gap var(--s2)
//   .chain six equal columns under a 1 px rule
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
    Rect chain;         // .chain box; its 1 px top rule is the first row of this box
    std::array<Rect, kStageCount> stages;   // each stage's border box, below the rule
    std::array<Rect, kStageCount> content;  // each stage's content box (padding removed)
    std::array<bool, kStageCount> divider;  // stage has the 1 px left rule (all but the first)
};

// scale is the device pixel ratio the window is drawn at; it only changes line-box rounding.
Layout computeLayout(float wDip, float hDip, float scale = 1.f);

// Rows inside a stage's content box (.stage { grid-template-rows: auto auto 1fr; gap: var(--s1) }),
// as baselines and the trace canvas box. The trace canvas sits in the implicit fourth row.
struct StageRows {
    float titleTop, titleBaseline;  // .stage h3 (t-md)
    float valueTop, valueBaseline;  // .stage .v (t-xl, its small shares the baseline)
    float subTop, subBaseline;      // .stage .sub (t-sm)
    Rect trace;                     // .stage canvas, height var(--s6), at the bottom
};
StageRows stageRows(const Rect& content, float scale);

}  // namespace om::ui
