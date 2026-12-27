#include "app/ui/layout.h"

#include "app/ui/text_style.h"
#include "app/ui/tokens.h"

#include <algorithm>
#include <cmath>

namespace om::ui {

LineBox lineBox(float sizeDip, float scale) {
    const float s = scale > 0.f ? scale : 1.f;
    // SkScalarRoundToScalar, i.e. floor(x + 0.5), on the device-pixel metrics.
    const float asc = std::floor(sizeDip * s * kFontAscentEm + 0.5f) / s;
    const float desc = std::floor(sizeDip * s * kFontDescentEm + 0.5f) / s;
    return {asc, desc};
}

Layout computeLayout(float wDip, float hDip, float scale) {
    Layout l;
    const float W = std::max(0.f, wDip), H = std::max(0.f, hDip);
    l.width = W;
    l.height = H;
    l.scale = scale > 0.f ? scale : 1.f;

    l.titlebar = {0.f, 0.f, W, kRail};
    l.top = {0.f, kRail, W, kTop};

    // .field { margin: var(--s2) var(--s7) 0 } in the minmax(0, 1fr) row above the chain.
    const float chainTop = std::max(l.top.bottom(), H - kChain);
    const float fieldTop = l.top.bottom() + kS2;
    l.field = {kS7, fieldTop, std::max(0.f, W - 2 * kS7), std::max(0.f, chainTop - fieldTop)};
    l.print = {l.field.x, l.field.y, std::max(0.f, l.field.w - kMeters - kS6), l.field.h};
    // .meters { grid-template-columns: 1fr 1fr; gap: var(--s2); padding-bottom: var(--s6) }
    const float meterW = (kMeters - kS2) / 2.f;
    const float meterH = std::max(0.f, l.field.h - kS6);
    l.meterIn = {l.print.right() + kS6, l.field.y, meterW, meterH};
    l.meterOut = {l.meterIn.right() + kS2, l.field.y, meterW, meterH};

    // .bottom { margin: 0 var(--s7) }, .six { grid-template-columns: repeat(6, 1fr); gap: 28px }
    constexpr float kGap = 28.f, kFace = 134.f, kFaceTop = 14.f;
    l.chain = {kS7, chainTop, std::max(0.f, W - 2 * kS7), std::max(0.f, H - chainTop)};
    const float colW = std::max(0.f, (l.chain.w - kGap * (kStageCount - 1)) / kStageCount);
    for (int i = 0; i < kStageCount; ++i) {
        const float x = l.chain.x + (colW + kGap) * float(i);
        l.stages[i] = {x, l.chain.y, colW, l.chain.h};
        l.faces[i] = {x, l.chain.y + kFaceTop, colW, kFace};
    }
    return l;
}

StageRows stageRows(const Rect& face, float scale) {
    // .ln { margin-top: 14px; align-items: baseline }: the 20 px value is the tallest on the line.
    const LineBox value = lineBox(textSpec(TextStyle::StageValue).size, scale), name = lineBox(kTmd, scale),
                  small = lineBox(kTsm, scale);
    StageRows r{};
    r.nameBaseline = face.bottom() + 14.f + std::max(value.ascent, name.ascent);
    // .nw { margin-top: 2px }
    r.subBaseline = r.nameBaseline + std::max({value.descent, name.descent, small.descent}) + 2.f + small.ascent;
    r.bottom = r.subBaseline + small.descent;
    return r;
}

}  // namespace om::ui
