#include "app/ui/layout.h"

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

    // .chain { grid-template-columns: repeat(6, 1fr); margin: 0 var(--s7); border-top: 1px }
    l.chain = {kS7, chainTop, std::max(0.f, W - 2 * kS7), std::max(0.f, H - chainTop)};
    const float colW = l.chain.w / kStageCount;
    const float stageH = std::max(0.f, l.chain.h - 1.f);
    for (int i = 0; i < kStageCount; ++i) {
        const Rect s{l.chain.x + colW * i, l.chain.y + 1.f, colW, stageH};
        l.stages[i] = s;
        // .stage { padding: var(--s5) var(--s5) var(--s4) 0 }
        // .stage + .stage { padding-left: var(--s5); border-left: 1px solid var(--line) }
        l.divider[i] = i > 0;
        const float left = i > 0 ? 1.f + kS5 : 0.f;
        l.content[i] = {s.x + left, s.y + kS5, std::max(0.f, s.w - left - kS5), std::max(0.f, s.h - kS5 - kS4)};
    }
    return l;
}

StageRows stageRows(const Rect& c, float scale) {
    StageRows r{};
    const LineBox title = lineBox(kTmd, scale);
    // .v holds the 32 px value and its 13 px unit on one baseline; the larger box wins both ways.
    const LineBox value = lineBox(kTxl, scale);
    const LineBox unit = lineBox(kTsm, scale);
    const float vAsc = std::max(value.ascent, unit.ascent), vDesc = std::max(value.descent, unit.descent);
    const LineBox sub = lineBox(kTsm, scale);
    r.titleTop = c.y;
    r.titleBaseline = r.titleTop + title.ascent;
    r.valueTop = r.titleTop + title.height() + kS1;
    r.valueBaseline = r.valueTop + vAsc;
    r.subTop = r.valueTop + vAsc + vDesc + kS1;
    r.subBaseline = r.subTop + sub.ascent;
    // .stage canvas { height: var(--s6); align-self: end } in the last (auto) row.
    r.trace = {c.x, c.bottom() - kS6, c.w, kS6};
    return r;
}

}  // namespace om::ui
