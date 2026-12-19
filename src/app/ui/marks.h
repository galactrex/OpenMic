#pragma once
// The two marks the window draws: OpenMic's Om monogram (the "cut" drawing of
// design/concepts/shared/om.js) and the Galactrex mark (gltx_mark_data.h, the brand's own vector).
#include "app/ui/gfx.h"

#include <cstdint>

namespace om::ui {

// The brand lockup on the window's left edge, shared by the top row and the rail above it so the
// two read as one column: the rail's Galactrex mark is centred on the Om's axis, and "Galactrex"
// starts where "OpenMic" starts.
inline constexpr float kOmMarkSize = 32.f;   // .brand svg { width: 32px }
inline constexpr float kOmRingInset = 2.5f;  // the ring's outer edge, (50 - 39 - 6.6 / 2) % of 32 px, to the half pixel
inline constexpr float kOmWordGap = 12.f;    // .brand { gap: var(--s3) }
// For a lockup whose ring meets the gutter at x: the mark's box, its centre and the word's left edge.
inline constexpr float omMarkX(float gutter) { return gutter - kOmRingInset; }
inline constexpr float omAxisX(float gutter) { return omMarkX(gutter) + kOmMarkSize / 2.f; }
inline constexpr float omWordX(float gutter) { return omMarkX(gutter) + kOmMarkSize + kOmWordGap; }

// The Om in a size x size box at (x, y): a ring and an M whose legs end on a circle inside it.
void drawOmMark(Gfx&, float x, float y, float size, std::uint32_t rgb);

// The Galactrex mark fitted into a size x size box at (x, y), centred like an SVG <img> with the
// default preserveAspectRatio (the mark is slightly wider than tall).
void drawGltxMark(Gfx&, float x, float y, float size, std::uint32_t rgb, float alpha = 1.f);

}  // namespace om::ui
