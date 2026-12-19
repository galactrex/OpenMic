#include "app/ui/overlay.h"

#include "app/ui/draw_util.h"
#include "app/ui/marks.h"
#include "app/ui/strings.h"
#include "app/ui/text_style.h"
#include "app/ui/titlebar.h"
#include "app/ui/tokens.h"

#include <algorithm>
#include <cmath>

namespace om::ui {

namespace {

// The voice menu's numbers (topbar.cpp): 6 DIP panel padding, 40 DIP rows, a 14 DIP dot column,
// 6 DIP around a rule, radius 12 outside and 6 on a row.
constexpr float kPad = 6.f, kDot = 14.f, kRuleGap = 6.f, kRadius = 12.f, kRowRadius = 6.f;
// The sheet: 32 DIP padding, at most 480 DIP wide, a 22 DIP title, 40 DIP field and buttons.
constexpr float kSheetPad = 32.f, kSheetMaxW = 480.f, kTitleSize = 22.f, kControlH = 40.f, kButtonPadX = 20.f;
constexpr float kBodyLeading = 22.f, kTitleLeading = 28.f, kParaGap = 10.f;
constexpr float kAboutMark = 32.f, kGltxMark = 20.f;

D2D1_ROUNDED_RECT grown(const Rect& r, float radius, float by) {
    const float rr = std::max(0.f, radius + by);
    return {{r.x - by, r.y - by, r.right() + by, r.bottom() + by}, rr, rr};
}

float centredIn(float y, float h, float sizeDip, float scale) {
    const LineBox b = lineBox(sizeDip, scale);
    return y + (h - b.height()) / 2.f + b.ascent;
}

// Words of text in lines no wider than width (a word wider than the line gets a line of its own).
std::vector<std::wstring> wrap(Gfx& gfx, const TextRun& run, const std::wstring& text, float width) {
    std::vector<std::wstring> lines;
    std::wstring line;
    size_t at = 0;
    while (at < text.size()) {
        size_t end = text.find(L' ', at);
        if (end == std::wstring::npos) end = text.size();
        const std::wstring word = text.substr(at, end - at);
        const std::wstring tryLine = line.empty() ? word : line + L" " + word;
        if (!line.empty() && textWidth(gfx, run, tryLine) > width) {
            lines.push_back(line);
            line = word;
        } else {
            line = tryLine;
        }
        at = end + 1;
    }
    if (!line.empty() || lines.empty()) lines.push_back(line);
    return lines;
}

// The layered shadow of the voice menu: each CSS box-shadow layer as eight rounded rectangles.
void layeredShadow(Gfx& gfx, const Rect& panel, float radius) {
    const struct {
        float dy, blur, alpha;
    } layers[] = {{2.f, 4.f, 0.35f}, {10.f, 24.f, 0.4f}, {24.f, 56.f, 0.45f}};
    constexpr int kSteps = 8;
    for (const auto& s : layers) {
        const float a = 1.f - std::pow(1.f - s.alpha, 1.f / kSteps);
        const Rect r{panel.x, panel.y + s.dy, panel.w, panel.h};
        for (int k = 0; k < kSteps; ++k) {
            const float by = -s.blur / 2.f + 1.5f * s.blur * (k + 0.5f) / kSteps;
            gfx.dc()->FillRoundedRectangle(grown(r, radius, by), gfx.brush(kShadow, a));
        }
    }
}

const TextRun kRowRun{TextStyle::Button};
const TextRun kTrailRun{TextStyle::Edited};
const TextRun kTitleRun{TextStyle::Word, kPearl, 1.f, kTitleSize};
const TextRun kBodyRun{TextStyle::Button};
const TextRun kPrimaryRun{TextStyle::AbOn};

}  // namespace

OverlayGeometry overlayGeometry(Gfx& gfx, const Layout& l, const TopBarState& top, const MenuView& menu,
                                const SheetView& sheet) {
    OverlayGeometry g;
    if (menu.kind != MenuKind::None) {
        const float textX = kS3 + kDot + kS3;
        float content = 0.f;
        for (const MenuRow& r : menu.rows) {
            float w = textWidth(gfx, kRowRun, r.text);
            if (!r.trail.empty()) w += kS5 + textWidth(gfx, kTrailRun, r.trail);
            content = std::max(content, w);
        }
        const float w = std::max(kMenuMinWidthDip, 2.f * kPad + textX + content + kS3);
        float h = 2.f * kPad;
        for (const MenuRow& r : menu.rows) h += kMenuRowDip + (r.ruleBefore ? 2.f * kRuleGap + 1.f : 0.f);
        Rect& p = g.map.menuPanel;
        if (menu.kind == MenuKind::Mic) {
            const TopBarGeometry tg = topBarGeometry(gfx, l, top);
            p = {tg.micLabelX, l.top.y + l.top.h / 2.f + 14.f + kS3, w, h};
        } else {
            // Under the three-dot cap, its right edge on the cap's, clear of the window's edge.
            const RectF cap = titleBarLayout(l.width).more;
            p = {std::max(kS3, cap.right - w), l.titlebar.y + kRail + kS1, w, h};
        }
        float y = p.y + kPad;
        for (const MenuRow& r : menu.rows) {
            if (r.ruleBefore) {
                g.menuRules.push_back(y + kRuleGap);
                y += 2.f * kRuleGap + 1.f;
            }
            g.map.menuRows.push_back({p.x + kPad, y, w - 2.f * kPad, kMenuRowDip});
            y += kMenuRowDip;
        }
    }
    if (sheet.kind != SheetKind::None) {
        const float w = std::min(kSheetMaxW, l.width - 2.f * kS7);
        const float inner = w - 2.f * kSheetPad;
        const LineBox tb = lineBox(kTitleSize, l.scale), bb = lineBox(kTmd, l.scale), sb = lineBox(kTsm, l.scale);
        // Laid out from y = 0, then moved to the window's middle once the height is known.
        float y = kSheetPad;
        // About: the Om sits left of the title, so the title starts after it.
        const float titleIndent = sheet.kind == SheetKind::About ? kAboutMark + kS3 : 0.f;
        if (sheet.kind == SheetKind::About) y += (kAboutMark - tb.height()) / 2.f;
        for (const std::wstring& line : wrap(gfx, kTitleRun, sheet.title, inner - titleIndent)) {
            g.title.push_back({line, y + tb.ascent, titleIndent});
            y += kTitleLeading;
        }
        y += tb.height() - kTitleLeading + kS3;
        for (size_t i = 0; i < sheet.body.size(); ++i) {
            if (i) y += kParaGap;
            for (const std::wstring& line : wrap(gfx, kBodyRun, sheet.body[i], inner)) {
                g.body.push_back({line, y + bb.ascent});
                y += kBodyLeading;
            }
        }
        if (sheet.field) {
            y += kS5;
            g.map.field = {kSheetPad, y, inner, kControlH};
            y += kControlH;
            g.errorBaseline = y + kS2 + sb.ascent;
            y += kS2 + sb.height();
        }
        if (sheet.kind == SheetKind::Working) y += kS5;  // room for the moving line
        const bool buttons = !sheet.primary.empty() || !sheet.secondary.empty();
        if (buttons) {
            y += kS6;
            float right = kSheetPad + inner;
            if (!sheet.primary.empty()) {
                const float bw = textWidth(gfx, kPrimaryRun, sheet.primary) + 2.f * kButtonPadX;
                g.map.primary = {right - bw, y, bw, kControlH};
                right -= bw + kS2;
            }
            if (!sheet.secondary.empty()) {
                const float bw = textWidth(gfx, kBodyRun, sheet.secondary) + 2.f * kButtonPadX;
                g.map.secondary = {right - bw, y, bw, kControlH};
            }
            y += kControlH;
        }
        const float h = y + kSheetPad;
        // Centred on the window below the rail, a little above the middle, where the eye lands.
        const float below = l.titlebar.y + kRail;
        const float ox = l.width / 2.f - w / 2.f;
        const float oy = std::max(below + kS5, below + (l.height - below - h) * 0.42f);
        g.map.sheetPanel = {ox, oy, w, h};
        auto move = [&](Rect& r) {
            if (r.w > 0.f) r = {r.x + ox, r.y + oy, r.w, r.h};
        };
        move(g.map.field);
        move(g.map.primary);
        move(g.map.secondary);
        for (auto& line : g.title) line.baseline += oy;
        for (auto& line : g.body) line.baseline += oy;
        g.errorBaseline += oy;
    }
    return g;
}

void drawOverlay(Gfx& gfx, const Layout& l, const TopBarState& top, const MenuView& menu, const SheetView& sheet,
                 int sheetHot, bool caretOn, double nowSec) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || (menu.kind == MenuKind::None && sheet.kind == SheetKind::None)) return;
    const OverlayGeometry g = overlayGeometry(gfx, l, top, menu, sheet);

    if (menu.kind != MenuKind::None) {
        const Rect& p = g.map.menuPanel;
        layeredShadow(gfx, p, kRadius);
        dc->FillRoundedRectangle(grown(p, kRadius, 0.f), gfx.brush(kMenu));
        dc->DrawRoundedRectangle(grown(p, kRadius, 0.5f), gfx.brush(kEdge), 1.f);
        for (const float ry : g.menuRules) {
            const D2D1_RECT_F rule{p.x + kPad + 4.f, ry, p.right() - kPad - 4.f, ry + 1.f};
            dc->FillRectangle(&rule, gfx.brush(kLine));
        }
        const float textX = kS3 + kDot + kS3;
        for (size_t i = 0; i < menu.rows.size(); ++i) {
            const MenuRow& row = menu.rows[i];
            const Rect& r = g.map.menuRows[i];
            const bool lit = int(i) == menu.hot;
            if (lit) dc->FillRoundedRectangle(grown(r, kRowRadius, 0.f), gfx.brush(kMenuHot));
            if (row.on) dc->FillEllipse({{r.x + kS3 + 7.f, r.y + r.h / 2.f}, 3.f, 3.f}, gfx.brush(kAccent));
            const std::uint32_t ink = row.dim ? (lit ? kMist : kDim) : (lit || row.on ? kPearl : kMist);
            drawText(gfx, {TextStyle::Button, ink}, row.text, r.x + textX, centredIn(r.y, r.h, kTmd, l.scale));
            if (!row.trail.empty())
                drawText(gfx, {TextStyle::Edited, kDim}, row.trail, r.right() - kS3, centredIn(r.y, r.h, kTsm, l.scale),
                         Align::Right);
        }
    }

    if (sheet.kind != SheetKind::None) {
        // The screen steps back under the sheet; the sheet is the only thing to answer.
        const D2D1_RECT_F all{0.f, 0.f, l.width, l.height};
        dc->FillRectangle(&all, gfx.brush(kShadow, 0.62f));
        const Rect& p = g.map.sheetPanel;
        constexpr float kSheetRadius = 16.f;
        layeredShadow(gfx, p, kSheetRadius);
        dc->FillRoundedRectangle(grown(p, kSheetRadius, 0.f), gfx.brush(kMenu));
        dc->DrawRoundedRectangle(grown(p, kSheetRadius, 0.5f), gfx.brush(kEdge), 1.f);
        for (const auto& line : g.title) drawText(gfx, kTitleRun, line.text, p.x + kSheetPad + line.indent, line.baseline);
        if (sheet.kind == SheetKind::About && !g.title.empty()) {
            // The Om left of the title, centred on its line; the Galactrex mark and name at the foot,
            // centred on the Close button's row.
            const LineBox tb = lineBox(kTitleSize, l.scale);
            const float titleMid = g.title.front().baseline - tb.ascent + tb.height() / 2.f;
            drawOmMark(gfx, p.x + kSheetPad - kOmRingInset, titleMid - kAboutMark / 2.f, kAboutMark, kPearl);
            const Rect& b = g.map.primary;
            const float mid = b.y + b.h / 2.f;
            drawGltxMark(gfx, p.x + kSheetPad, mid - kGltxMark / 2.f, kGltxMark, 0xFFFFFF, 0.86f);
            drawText(gfx, {TextStyle::Button, kMist}, str::kMaker, p.x + kSheetPad + kGltxMark + kS2,
                     centredIn(b.y, b.h, kTmd, l.scale));
        }
        for (const auto& line : g.body) drawText(gfx, {TextStyle::Button, kMist}, line.text, p.x + kSheetPad, line.baseline);

        if (sheet.kind == SheetKind::Working) {
            // While Windows works: a 2 DIP track along the sheet's foot with a segment a third of
            // its width sweeping across every 1.6 s, eased so it slows into each end.
            const float x0 = p.x + kSheetPad, x1 = p.right() - kSheetPad, y = p.bottom() - kSheetPad / 2.f - 1.f;
            const D2D1_ROUNDED_RECT track{{x0, y, x1, y + 2.f}, 1.f, 1.f};
            dc->FillRoundedRectangle(track, gfx.brush(kLine));
            const double t = std::fmod(nowSec / 1.6, 1.0);
            const float e = float(0.5 - 0.5 * std::cos(t * 2.0 * 3.14159265358979));
            const float seg = (x1 - x0) / 3.f, sx = x0 + e * (x1 - x0 - seg);
            const GradientStop stops[] = {{0.f, kAccent, 0.f}, {0.5f, kAccent, 1.f}, {1.f, kAccent, 0.f}};
            if (auto fade = linearGradient(gfx, {sx, y}, {sx + seg, y}, stops, 3))
                dc->FillRoundedRectangle({{sx, y, sx + seg, y + 2.f}, 1.f, 1.f}, fade.Get());
        }

        if (sheet.field) {
            const Rect& f = g.map.field;
            constexpr float kFieldRadius = 8.f;
            dc->FillRoundedRectangle(grown(f, kFieldRadius, 0.f), gfx.brush(kInk));
            dc->DrawRoundedRectangle(grown(f, kFieldRadius, -0.5f),
                                     gfx.brush(sheet.fieldError.empty() ? kAccent : kDanger, 0.9f), 1.f);
            const float base = centredIn(f.y, f.h, kTmd, l.scale);
            const float tw = drawText(gfx, {TextStyle::Mic, kPearl}, sheet.fieldText, f.x + kS3, base);
            if (caretOn) {
                const LineBox b = lineBox(kTmd, l.scale);
                const float cx = f.x + kS3 + tw + 2.f;  // clear of the last glyph
                const D2D1_RECT_F caret{cx, base - b.ascent + 2.f, cx + 1.5f, base + b.descent - 2.f};
                dc->FillRectangle(&caret, gfx.brush(kAccent));
            }
            if (!sheet.fieldError.empty())
                drawText(gfx, {TextStyle::Edited, kDanger}, sheet.fieldError, f.x, g.errorBaseline);
        }

        if (!sheet.secondary.empty()) {
            const Rect& b = g.map.secondary;
            if (sheetHot == 2) dc->FillRoundedRectangle(grown(b, b.h / 2.f, 0.f), gfx.brush(kMenuHot));
            drawText(gfx, {TextStyle::Button, sheetHot == 2 ? kPearl : kMist}, sheet.secondary, b.x + b.w / 2.f,
                     centredIn(b.y, b.h, kTmd, l.scale), Align::Center);
        }
        if (!sheet.primary.empty()) {
            const Rect& b = g.map.primary;
            const std::uint32_t fill = sheet.danger ? kDanger : kAccent;
            dc->FillRoundedRectangle(grown(b, b.h / 2.f, 0.f), gfx.brush(fill, sheetHot == 1 ? 1.f : 0.9f));
            if (sheetHot == 1) dc->DrawRoundedRectangle(grown(b, b.h / 2.f, 1.5f), gfx.brush(fill, 0.35f), 1.f);
            drawText(gfx, {TextStyle::AbOn, kInk}, sheet.primary, b.x + b.w / 2.f, centredIn(b.y, b.h, kTmd, l.scale),
                     Align::Center);
        }
    }
}

}  // namespace om::ui
