#include "app/ui/topbar.h"

#include "app/ui/draw_util.h"
#include "app/ui/marks.h"
#include "app/ui/strings.h"
#include "app/ui/tokens.h"

#include <d2d1_1helper.h>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kMark = kOmMarkSize;
constexpr float kDivider = 28.f;  // .mic { height: 28px; border-left: 1px solid var(--line) }

// The baseline of a flex item whose box is one line of sizeDip, centred in the top row
// (.top { align-items: center }).
float centredBaseline(const Layout& l, float sizeDip) {
    const LineBox b = lineBox(sizeDip, l.scale);
    return l.top.y + (l.top.h - b.height()) / 2.f + b.ascent;
}

ComPtr<ID2D1PathGeometry> polyline(Gfx& gfx, std::initializer_list<D2D1_POINT_2F> pts) {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(gfx.d2d()->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    auto it = pts.begin();
    sink->BeginFigure(*it, D2D1_FIGURE_BEGIN_HOLLOW);
    for (++it; it != pts.end(); ++it) sink->AddLine(*it);
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    return SUCCEEDED(sink->Close()) ? path : nullptr;
}

// .power svg: <path d="M9 2v6"/><path d="M5 4.6a6 6 0 1 0 8 0"/>, 18 x 18 at (ox, oy).
ComPtr<ID2D1PathGeometry> powerGlyph(Gfx& gfx, float ox, float oy) {
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(gfx.d2d()->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return nullptr;
    sink->BeginFigure({ox + 9.f, oy + 2.f}, D2D1_FIGURE_BEGIN_HOLLOW);
    sink->AddLine({ox + 9.f, oy + 8.f});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->BeginFigure({ox + 5.f, oy + 4.6f}, D2D1_FIGURE_BEGIN_HOLLOW);
    // SVG arc flags large-arc 1, sweep 0: the long way round, counter-clockwise on screen.
    sink->AddArc({{ox + 13.f, oy + 4.6f}, {6.f, 6.f}, 0.f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    return SUCCEEDED(sink->Close()) ? path : nullptr;
}

// A box of one text line (or knob) of height h centred on the top row, grown to the minimum
// target height.
Rect rowBox(const Layout& l, float x, float w, float h) {
    const float th = std::max(h, kMinTargetDip);
    return {x, l.top.y + (l.top.h - th) / 2.f, w, th};
}

// The 1 px var(--line) rule, 28 px tall, that starts the .mic and .voice pickers (border-left).
void drawDivider(Gfx& gfx, const Layout& l, float x) {
    const D2D1_RECT_F rule{x, l.top.y + (l.top.h - kDivider) / 2.f, x + 1.f, l.top.y + (l.top.h + kDivider) / 2.f};
    gfx.dc()->FillRectangle(&rule, gfx.brush(kLine));
}

// <svg viewBox="0 0 12 12"><path d="M2 4.5l4 4 4-4"/></svg>, stroke 1.6, centred on the row.
void drawChevron(Gfx& gfx, const Layout& l, float x, std::uint32_t ink) {
    const float cy = l.top.y + l.top.h / 2.f - 6.f;
    if (auto chevron = polyline(gfx, {{x + 2.f, cy + 4.5f}, {x + 6.f, cy + 8.5f}, {x + 10.f, cy + 4.5f}}))
        gfx.dc()->DrawGeometry(chevron.Get(), gfx.brush(ink), 1.6f, strokeStyle(gfx, D2D1_CAP_STYLE_FLAT, 4.f).Get());
}

// A rounded rectangle grown by `by` on every side, its radius grown with it (never below 0).
D2D1_ROUNDED_RECT grown(const Rect& r, float radius, float by) {
    const float rr = std::max(0.f, radius + by);
    return {{r.x - by, r.y - by, r.right() + by, r.bottom() + by}, rr, rr};
}

// The baseline of one line of sizeDip centred in a box from y to y + h.
float centredIn(float y, float h, float sizeDip, float scale) {
    const LineBox b = lineBox(sizeDip, scale);
    return y + (h - b.height()) / 2.f + b.ascent;
}

constexpr float kMicNameMin = 96.f;
constexpr float kPillH = 32.f, kPillPad = 14.f;
constexpr float kNarrowDip = 1240.f;  // @media (max-width: 1240px): the row's gaps close up

const wchar_t* voiceTag(bool byAuto) { return byAuto ? str::kByAuto : str::kEdited; }

// The picker name as it fits in maxW: whole, or its longest start with an ellipsis.
std::wstring fitted(Gfx& gfx, const std::wstring& name, float maxW) {
    if (textWidth(gfx, {TextStyle::Mic}, name) <= maxW) return name;
    const auto cut = [&](std::size_t n) {
        if (n > 0 && IS_HIGH_SURROGATE(name[n - 1])) --n;
        while (n > 0 && name[n - 1] == L' ') --n;
        return name.substr(0, n) + L'\u2026';
    };
    std::size_t lo = 0, hi = name.size();  // cut(lo) fits, or is the ellipsis alone
    while (hi - lo > 1) {
        const std::size_t mid = lo + (hi - lo) / 2;
        (textWidth(gfx, {TextStyle::Mic}, cut(mid)) <= maxW ? lo : hi) = mid;
    }
    return cut(lo);
}

}  // namespace

TopBarGeometry topBarGeometry(Gfx& gfx, const Layout& l, const TopBarState& st) {
    TopBarGeometry g;
    const float left = l.top.x + kS7, right = l.top.right() - kS7;  // .top { padding: 0 var(--s7) }
    const float lh15 = lineBox(kTmd, l.scale).height();
    const float gap = l.width > kNarrowDip ? kS6 : kS5;

    // Right side, laid out from the right edge: .power, the 40 px knob alone, then .ab (A, B,
    // Compare with var(--s5) gaps) var(--s6) before it.
    g.knobX = right - kS7;
    g.power = rowBox(l, g.knobX, kS7, kS7);

    // The heard side is set in the AbOn style; widths follow the style each letter is drawn in.
    g.wA = textWidth(gfx, {st.bypassed ? TextStyle::AbOff : TextStyle::AbOn}, L"A");
    g.wB = textWidth(gfx, {st.bypassed ? TextStyle::AbOn : TextStyle::AbOff}, L"B");
    const float wC = textWidth(gfx, {TextStyle::AbOff}, str::kCompare);
    g.abX = g.knobX - gap - (g.wA + kS5 + g.wB + kS5 + wC);
    g.bX = g.abX + g.wA + kS5;
    g.compareX = g.bX + g.wB + kS5;
    // Each letter's box reaches halfway into the gaps around it, so the small letters are easy to hit.
    g.abA = rowBox(l, g.abX - kS5 / 2.f, g.wA + kS5, lh15);
    g.abB = rowBox(l, g.bX - kS5 / 2.f, g.wB + kS5, lh15);

    // .brand: the 32 px Om, var(--s3), then .word "OpenMic", both centred on the row.
    // The ring, not the mark's box, meets the gutter like the text edges below it (.brand svg { margin-left }).
    g.markX = omMarkX(left);
    g.markY = l.top.y + (l.top.h - kMark) / 2.f;
    g.wordBaseline = centredBaseline(l, textSpec(TextStyle::Word).size);
    g.wordX = omWordX(left);
    // .lock { align-items: baseline; gap: var(--s2) }: "by Galactrex" (t-sm, mist) after the word.
    g.byX = g.wordX + textWidth(gfx, {TextStyle::Word}, str::kAppName) + kS2;
    const float wordEnd = g.byX + textWidth(gfx, {TextStyle::StageSub}, str::kByline);

    // .mic, var(--s6) after the brand: a 1 px var(--line) rule 28 px tall (border-left), then
    // var(--s6) of padding before "Mic", the device name and a chevron, gap var(--s3).
    g.baseline15 = centredBaseline(l, kTmd);
    g.dividerX = wordEnd + gap;
    g.micLabelX = g.dividerX + 1.f + gap;
    g.micNameX = g.micLabelX + textWidth(gfx, {TextStyle::Button}, str::kMicLabel) + kS3;
    // What is left for the two names once the voice picker's other parts and Auto (below) end a gap
    // before "A". The mic's name gives way first, down to kMicNameMin; then the voice's.
    const float voiceLabelW = textWidth(gfx, {TextStyle::Button}, str::kVoiceLabel);
    const float editedW = st.edited ? textWidth(gfx, {TextStyle::Edited}, voiceTag(st.byAuto)) + kS3 : 0.f;
    const float pillW = 2.f * kPillPad + textWidth(gfx, {TextStyle::Pill}, str::kAuto);
    const float room = g.abX - gap - (gap - kS2 + pillW) - g.micNameX -
                       (kS3 + 12.f + gap + 1.f + gap + voiceLabelW + kS3 + kS3 + editedW + 12.f);
    const float voiceNatural = textWidth(gfx, {TextStyle::Mic}, st.voiceName);
    g.micName = fitted(gfx, st.micName, std::max(kMicNameMin, room - voiceNatural));
    const float micW = textWidth(gfx, {TextStyle::Mic}, g.micName);
    g.voiceName = fitted(gfx, st.voiceName, room - micW);
    g.chevronX = g.micNameX + micW + kS3;
    g.mic = rowBox(l, g.micLabelX, g.chevronX + 12.f - g.micLabelX, lh15);

    // .voice, var(--s6) after .mic, built the same way: "Voice", the voice's name, "edited" while
    // the settings differ from it (13 px, centred on the row like the rest), and the chevron.
    g.baseline13 = centredBaseline(l, kTsm);
    g.voiceDividerX = g.chevronX + 12.f + gap;
    g.voiceLabelX = g.voiceDividerX + 1.f + gap;
    g.voiceNameX = g.voiceLabelX + voiceLabelW + kS3;
    float vx = g.voiceNameX + textWidth(gfx, {TextStyle::Mic}, g.voiceName) + kS3;
    if (st.edited) {
        g.voiceEditedX = vx;
        vx += editedW;
    }
    g.voiceChevronX = vx;
    g.voice = rowBox(l, g.voiceLabelX, vx + 12.f - g.voiceLabelX, lh15);
    // .btn { height: 32px; padding: 0 14px; margin-left: -8px }: Auto belongs to the voice before it.
    g.autoPill = rowBox(l, vx + 12.f + gap - kS2, pillW, kPillH);

    return g;
}

void drawTopBar(Gfx& gfx, const Layout& l, const TopBarState& st) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const TopBarGeometry g = topBarGeometry(gfx, l, st);

    drawOmMark(gfx, g.markX, g.markY, kMark, kPearl);
    drawText(gfx, {TextStyle::Word, kPearl}, str::kAppName, g.wordX, g.wordBaseline);
    drawText(gfx, {TextStyle::StageSub, kMist}, str::kByline, g.byX, g.wordBaseline);

    drawDivider(gfx, l, g.dividerX);
    const std::uint32_t micInk = st.hot == TopHot::Mic ? kPearl : kMist;
    drawText(gfx, {TextStyle::Button, micInk}, str::kMicLabel, g.micLabelX, g.baseline15);
    drawText(gfx, {TextStyle::Mic, kPearl}, g.micName, g.micNameX, g.baseline15);
    if (!st.namesOnly) drawChevron(gfx, l, g.chevronX, micInk);

    drawDivider(gfx, l, g.voiceDividerX);
    const std::uint32_t voiceInk = st.hot == TopHot::Voice ? kPearl : kMist;
    drawText(gfx, {TextStyle::Button, voiceInk}, str::kVoiceLabel, g.voiceLabelX, g.baseline15);
    drawText(gfx, {TextStyle::Mic, kPearl}, g.voiceName, g.voiceNameX, g.baseline15);
    if (st.edited) drawText(gfx, {TextStyle::Edited, kAccent}, voiceTag(st.byAuto), g.voiceEditedX, g.baseline13);
    if (st.namesOnly) return;
    drawChevron(gfx, l, g.voiceChevronX, voiceInk);

    const bool hotPill = st.hot == TopHot::Auto;
    dc->FillRoundedRectangle(grown(g.autoPill, kPillH / 2.f, 0.f), gfx.brush(hotPill ? kKnobHi : kKnobLo));
    dc->DrawRoundedRectangle(grown(g.autoPill, kPillH / 2.f, -0.5f), gfx.brush(hotPill ? kUnlit : kEdge), 1.f);
    drawText(gfx, {TextStyle::Pill, kPearl}, str::kAuto, g.autoPill.x + kPillPad,
             centredIn(g.autoPill.y, g.autoPill.h, textSpec(TextStyle::Pill).size, l.scale));

    const float knob = kS7;
    const D2D1_POINT_2F c{g.knobX + knob / 2.f, l.top.y + l.top.h / 2.f};
    // radial-gradient(circle at 50% 35%, var(--knob-hi), var(--knob-lo)): farthest-corner radius.
    const D2D1_POINT_2F hot{c.x, c.y - knob / 2.f + 0.35f * knob};
    const float farX = knob / 2.f, farY = knob - 0.35f * knob;
    const float farR = std::sqrt(farX * farX + farY * farY);
    const GradientStop knobStops[] = {{0.f, kKnobHi, 1.f}, {1.f, kKnobLo, 1.f}};
    if (auto rg = radialGradient(gfx, hot, farR, farR, knobStops, UINT32(std::size(knobStops))))
        dc->FillEllipse({c, knob / 2.f, knob / 2.f}, rg.Get());
    // box-shadow: 0 0 0 1px var(--edge): a 1 px ring just outside the knob.
    dc->DrawEllipse({c, knob / 2.f + 0.5f, knob / 2.f + 0.5f}, gfx.brush(st.hot == TopHot::Power ? kUnlit : kEdge), 1.f);
    // Off: the glyph goes from the accent "live" colour to the unlit blue of an unchosen voice.
    if (auto glyph = powerGlyph(gfx, c.x - 9.f, c.y - 9.f))
        dc->DrawGeometry(glyph.Get(), gfx.brush(st.powerOn ? kAccent : kUnlit), 1.8f,
                         strokeStyle(gfx, D2D1_CAP_STYLE_ROUND, 4.f).Get());

    const bool b = st.bypassed;
    // The side not being heard brightens under the pointer (dim -> mist); the heard side is already pearl.
    const std::uint32_t offA = st.hot == TopHot::A ? kMist : kDim, offB = st.hot == TopHot::B ? kMist : kDim;
    drawText(gfx, {b ? TextStyle::AbOff : TextStyle::AbOn, b ? offA : kPearl}, L"A", g.abX, g.baseline15);
    drawText(gfx, {b ? TextStyle::AbOn : TextStyle::AbOff, b ? kPearl : offB}, L"B", g.bX, g.baseline15);
    drawText(gfx, {TextStyle::AbOff, kDim}, str::kCompare, g.compareX, g.baseline15);
    // .ab b::after: left/right -2px, bottom -var(--s2), height 2px, radius 1px, accent; under the heard side.
    const LineBox ab = lineBox(kTmd, l.scale);
    const float abBottom = l.top.y + (l.top.h - ab.height()) / 2.f + ab.height();
    const float ux = b ? g.bX : g.abX, uw = b ? g.wB : g.wA;
    const D2D1_ROUNDED_RECT underline{{ux - 2.f, abBottom + kS2 - 2.f, ux + uw + 2.f, abBottom + kS2}, 1.f, 1.f};
    dc->FillRoundedRectangle(underline, gfx.brush(kAccent));
}

VoiceMenuGeometry voiceMenuGeometry(Gfx& gfx, const Layout& l, const TopBarGeometry& tg, const VoiceMenuState& st) {
    // .menu { padding: 6px; min-width: 260px } at left: var(--s6) of .voice's padding box (its
    // "Voice" label), top: calc(100% + 12px) of the 28 px picker. Rows: .menu div { height: 40px;
    // padding: 0 var(--s3); gap: var(--s3) } holding a 14 px dot column, the name and, on the
    // selected row, "edited" pushed to the right (margin-left: auto). .menu hr { margin: 6px 4px }.
    constexpr float kPad = 6.f, kDot = 14.f, kRuleGap = 6.f;
    VoiceMenuGeometry g;
    const float textX = kS3 + kDot + kS3;
    float content = textWidth(gfx, {TextStyle::Button}, str::kSaveVoiceRow);
    for (std::size_t i = 0; i < st.names.size(); ++i) {
        float w = textWidth(gfx, {TextStyle::Button}, st.names[i]);
        if (int(i) == st.selected && st.edited) w += kS3 + textWidth(gfx, {TextStyle::Edited}, voiceTag(st.byAuto));
        content = std::max(content, w);
    }
    const float w = std::max(kMenuMinWidthDip, 2.f * kPad + textX + content + kS3);
    const float n = float(st.names.size());
    const float top = l.top.y + l.top.h / 2.f + kDivider / 2.f + kS3, rest = 2.f * kPad + 2.f * kRuleGap + 1.f;
    // Many saved voices: the rows close up so that the last one stays inside the window.
    const float rowH = std::clamp((l.height - kS3 - top - rest) / (n + 1.f), 20.f, kMenuRowDip);
    g.panel = {tg.voiceLabelX, top, w, rest + rowH * (n + 1.f)};
    float y = g.panel.y + kPad;
    for (std::size_t i = 0; i < st.names.size(); ++i, y += rowH)
        g.items.push_back({g.panel.x + kPad, y, w - 2.f * kPad, rowH});
    g.ruleY = y + kRuleGap;
    g.save = {g.panel.x + kPad, g.ruleY + 1.f + kRuleGap, w - 2.f * kPad, rowH};
    return g;
}

void drawVoiceMenu(Gfx& gfx, const Layout& l, const TopBarState& top, const VoiceMenuState& st) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || !st.open) return;
    const VoiceMenuGeometry g = voiceMenuGeometry(gfx, l, topBarGeometry(gfx, l, top), st);
    constexpr float kRadius = 12.f, kRowRadius = 6.f;  // the row's: the panel's minus its 6 px padding

    // box-shadow: 0 2px 4px .35, 0 10px 24px .4, 0 24px 56px .45 in kShadow. Each blur is laid as
    // eight rounded rectangles growing from half the blur inside the edge to the full blur outside
    // it, their alphas set so the eight together reach the layer's alpha: a soft falloff, not one
    // hard-edged dark slab.
    const struct {
        float dy, blur, alpha;
    } layers[] = {{2.f, 4.f, 0.35f}, {10.f, 24.f, 0.4f}, {24.f, 56.f, 0.45f}};
    constexpr int kSteps = 8;
    for (const auto& s : layers) {
        const float a = 1.f - std::pow(1.f - s.alpha, 1.f / kSteps);
        const Rect r{g.panel.x, g.panel.y + s.dy, g.panel.w, g.panel.h};
        for (int k = 0; k < kSteps; ++k) {
            const float by = -s.blur / 2.f + 1.5f * s.blur * (k + 0.5f) / kSteps;
            dc->FillRoundedRectangle(grown(r, kRadius, by), gfx.brush(kShadow, a));
        }
    }
    dc->FillRoundedRectangle(grown(g.panel, kRadius, 0.f), gfx.brush(kMenu));
    // box-shadow: 0 0 0 1px var(--edge): a 1 px ring just outside the panel.
    dc->DrawRoundedRectangle(grown(g.panel, kRadius, 0.5f), gfx.brush(kEdge), 1.f);

    const float textX = kS3 + 14.f + kS3;
    const auto row = [&](const Rect& r, const std::wstring& text, bool lit, bool on, bool edited) {
        if (lit) dc->FillRoundedRectangle(grown(r, kRowRadius, 0.f), gfx.brush(kMenuHot));
        // .menu div.on i::before: a 6 px accent dot, 4 px into the 14 px column.
        if (on) dc->FillEllipse({{r.x + kS3 + 7.f, r.y + r.h / 2.f}, 3.f, 3.f}, gfx.brush(kAccent));
        drawText(gfx, {TextStyle::Button, lit || on ? kPearl : kMist}, text, r.x + textX,
                 centredIn(r.y, r.h, kTmd, l.scale));
        if (edited)
            drawText(gfx, {TextStyle::Edited, kAccent}, voiceTag(st.byAuto), r.right() - kS3, centredIn(r.y, r.h, kTsm, l.scale),
                     Align::Right);
    };
    for (std::size_t i = 0; i < g.items.size(); ++i) {
        const bool on = int(i) == st.selected;
        row(g.items[i], st.names[i], int(i) == st.hot, on, on && st.edited);
    }
    const D2D1_RECT_F rule{g.panel.x + 6.f + 4.f, g.ruleY, g.panel.right() - 6.f - 4.f, g.ruleY + 1.f};
    dc->FillRectangle(&rule, gfx.brush(kLine));
    row(g.save, str::kSaveVoiceRow, st.hot == int(st.names.size()), false, false);
}

}  // namespace om::ui
