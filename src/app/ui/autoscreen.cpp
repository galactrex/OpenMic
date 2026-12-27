#include "app/ui/autoscreen.h"

#include "app/ui/draw_util.h"
#include "app/ui/strings.h"
#include "app/ui/text_style.h"
#include "app/ui/tokens.h"

#include <algorithm>
#include <cmath>

namespace om::ui {

namespace {

constexpr float kTopY = 98.f;                    // .stagefull { top: 98px }
constexpr float kFoot = 36.f, kPill = 36.f;      // .foot { padding-bottom: 36px }, .btn { height: 36px }
constexpr float kPillPad = 18.f, kPlainPad = 6.f;
constexpr float kPlay = 52.f, kPlayGap = 14.f, kColGap = 40.f;
constexpr float kReadLeading = 72.f * 1.12f, kReadMax = 1240.f, kBodyLeading = 24.f, kBodyMax = 640.f;
constexpr std::uint32_t kAhead = 0x4A66A8;       // the After clip past the playhead

const TextRun kRead{TextStyle::ReadAloud};
const TextRun kSmall{TextStyle::Button, kMist};
const TextRun kLabel{TextStyle::Pill, kPearl, 1.f, kTmd};

float centred(float y, float h, float size, float scale) {
    const LineBox b = lineBox(size, scale);
    return y + (h - b.height()) / 2.f + b.ascent;
}

std::vector<std::wstring> words(const std::wstring& text) {
    std::vector<std::wstring> out;
    for (size_t at = 0; at < text.size();) {
        const size_t end = std::min(text.find(L' ', at), text.size());
        if (end > at) out.push_back(text.substr(at, end - at));
        at = end + 1;
    }
    return out;
}

// text-wrap: pretty, as far as it matters here: the last line never holds a single word.
std::vector<std::wstring> wrap(Gfx& gfx, const TextRun& run, const std::wstring& text, float width) {
    std::vector<std::vector<std::wstring>> lines(1);
    const auto join = [](const std::vector<std::wstring>& w) {
        std::wstring s;
        for (const std::wstring& x : w) s += (s.empty() ? L"" : L" ") + x;
        return s;
    };
    for (const std::wstring& w : words(text)) {
        std::vector<std::wstring> longer = lines.back();
        longer.push_back(w);
        if (!lines.back().empty() && textWidth(gfx, run, join(longer)) > width)
            lines.push_back({w});
        else
            lines.back() = std::move(longer);
    }
    if (lines.size() > 1 && lines.back().size() == 1 && lines[lines.size() - 2].size() > 2) {
        auto& above = lines[lines.size() - 2];
        lines.back().insert(lines.back().begin(), above.back());
        above.pop_back();
    }
    std::vector<std::wstring> out;
    for (const auto& l : lines) out.push_back(join(l));
    return out;
}

D2D1_ROUNDED_RECT round(const Rect& r, float by = 0.f) {
    return {{r.x - by, r.y - by, r.right() + by, r.bottom() + by}, r.h / 2.f + by, r.h / 2.f + by};
}

std::uint32_t mix(std::uint32_t a, std::uint32_t b, float t) {
    std::uint32_t out = 0;
    for (int s = 0; s <= 16; s += 8) {
        const float x = float((a >> s) & 255), y = float((b >> s) & 255);
        out |= std::uint32_t(std::lround(x + (y - x) * t)) << s;
    }
    return out;
}

void drawButton(Gfx& gfx, const Layout& l, const AutoView& v, AutoButton b, const Rect& r) {
    if (r.w <= 0.f) return;
    ID2D1DeviceContext* dc = gfx.dc();
    const bool hot = v.hot == b;
    std::uint32_t ink = kPearl;
    if (b == AutoButton::Keep || b == AutoButton::Again) {
        dc->FillRoundedRectangle(round(r), gfx.brush(kAccent, hot ? 1.f : 0.92f));
        ink = kInk;
    } else if (b == AutoButton::Undo || b == AutoButton::Close) {
        ink = hot ? kPearl : kMist;
    } else {
        dc->FillRoundedRectangle(round(r), gfx.brush(hot ? kKnobHi : kKnobLo));
        dc->DrawRoundedRectangle(round(r, -0.5f), gfx.brush(hot ? kUnlit : kEdge), 1.f);
    }
    TextRun run = kLabel;
    run.color = ink;
    drawText(gfx, run, autoLabel(b), r.x + r.w / 2.f, centred(r.y, r.h, kTmd, l.scale), Align::Center);
}

void drawPlay(Gfx& gfx, const AutoView& v, AutoButton b, const Rect& r) {
    ID2D1DeviceContext* dc = gfx.dc();
    const bool on = v.playing == b, hot = v.hot == b;
    dc->FillRoundedRectangle(round(r), gfx.brush(on ? kAccent : hot ? kKnobHi : kKnobLo));
    if (!on) dc->DrawRoundedRectangle(round(r, -0.5f), gfx.brush(hot ? kUnlit : kEdge), 1.f);
    const float x = r.x + (r.w - 18.f) / 2.f, y = r.y + (r.h - 18.f) / 2.f;
    if (on) {
        for (const float at : {4.f, 10.4f}) {
            const D2D1_RECT_F bar{x + at, y + 3.f, x + at + 3.6f, y + 15.f};
            dc->FillRectangle(&bar, gfx.brush(kInk));
        }
        return;
    }
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> geo;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(gfx.d2d()->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return;
    sink->BeginFigure({x + 5.f, y + 2.6f}, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine({x + 5.f, y + 15.4f});
    sink->AddLine({x + 15.4f, y + 9.f});
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (SUCCEEDED(sink->Close())) dc->FillGeometry(geo.Get(), gfx.brush(kAccent));
}

void bar(Gfx& gfx, const Rect& w, float pitch, size_t i, float h, std::uint32_t color) {
    h = std::clamp(h, 1.5f, w.h);
    const float x = w.x + pitch * float(i), y = w.y + (w.h - h) / 2.f, bw = pitch * 0.6f, r = std::min(bw, h) / 2.f;
    gfx.dc()->FillRoundedRectangle({{x, y, x + bw, y + h}, r, r}, gfx.brush(color));
}

}  // namespace

const wchar_t* autoLabel(AutoButton b) {
    switch (b) {
    case AutoButton::Stop: return str::kAutoStop;
    case AutoButton::PlayBefore: return str::kAutoBefore;
    case AutoButton::PlayAfter: return str::kAutoAfter;
    case AutoButton::Undo: return str::kAutoUndo;
    case AutoButton::Save: return str::kSaveVoiceRow;
    case AutoButton::Keep: return str::kAutoKeep;
    case AutoButton::Close: return str::kClose;
    case AutoButton::Again: return str::kAutoAgain;
    case AutoButton::None: break;
    }
    return L"";
}

AutoGeometry autoGeometry(Gfx& gfx, const Layout& l, const AutoView& v) {
    AutoGeometry g;
    if (v.stage == AutoStage::Off) return g;
    const float left = kS7, right = l.width - kS7, wide = right - left, footY = l.height - kFoot - kPill;
    g.footBaseline = centred(footY, kPill, kTmd, l.scale);
    const auto labelW = [&](AutoButton b) { return textWidth(gfx, kLabel, autoLabel(b)); };
    // From the right edge inwards.
    float x = right;
    const auto pill = [&](AutoButton b) {
        const float w = labelW(b) + 2.f * kPillPad;
        g.map[b] = {x - w, footY, w, kPill};
        x -= w + kS3;
    };
    const auto plain = [&](AutoButton b) { g.map[b] = {left - kPlainPad, footY, labelW(b) + 2.f * kPlainPad, kPill}; };

    if (v.stage == AutoStage::Result) {
        const LineBox text = lineBox(kTmd, l.scale);
        const float col = (wide - kColGap) / 2.f, room = footY - kS5 - kTopY;
        const float around = kPlay + kS2 + 6.f + kTmd * 1.5f;
        const float waveH = std::min(std::max(240.f, 0.46f * l.height), room - around);
        const float y = kTopY + (room + kS5 - around - waveH) / 2.f;
        for (int i = 0; i < 2; ++i) {
            const float cx = left + (col + kColGap) * float(i);
            g.map[i ? AutoButton::PlayAfter : AutoButton::PlayBefore] = {cx, y, kPlay, kPlay};
            g.wave[i] = {cx, y + kPlay + kS2, col, waveH};
        }
        g.sideBaseline = centred(y, kPlay, kTxl, l.scale);
        g.lineBaseline = g.wave[0].bottom() + 6.f + (kTmd * 1.5f - text.height()) / 2.f + text.ascent;
        plain(AutoButton::Undo);
        pill(AutoButton::Keep);
        pill(AutoButton::Save);
        return g;
    }

    const bool refused = v.stage == AutoStage::Refused;
    g.lines = wrap(gfx, kRead, refused ? v.title : str::kAutoLine, std::min(kReadMax, wide));
    g.leading = kReadLeading;
    const float y = kTopY + 0.05f * l.height;
    g.firstBaseline = centred(y, kReadLeading, 72.f, l.scale);
    const float end = y + kReadLeading * float(g.lines.size());
    if (refused) {
        g.body = wrap(gfx, kSmall, v.body, kBodyMax);
        g.bodyBaseline = centred(end + kS5, kBodyLeading, kTmd, l.scale);
        plain(AutoButton::Close);
        pill(AutoButton::Again);
        return g;
    }
    const float room = footY - end, h = std::min(260.f, room - 2.f * kS4);
    g.wave[0] = {left, end + (room - h) / 2.f, wide, h};
    if (v.stage == AutoStage::Listening) pill(AutoButton::Stop);
    return g;
}

void drawAuto(Gfx& gfx, const Layout& l, const AutoView& v) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || v.stage == AutoStage::Off) return;
    const AutoGeometry g = autoGeometry(gfx, l, v);

    if (v.stage == AutoStage::Result) {
        const float loud = std::max(v.after.empty() ? 0.f : *std::max_element(v.after.begin(), v.after.end()),
                                    v.before.empty() ? 0.f : *std::max_element(v.before.begin(), v.before.end()));
        // One scale for both sides, so louder looks louder.
        const float gain = 0.78f / std::max(loud, 0.05f);
        for (int i = 0; i < 2; ++i) {
            const AutoButton side = i ? AutoButton::PlayAfter : AutoButton::PlayBefore;
            const Rect& b = g.map[side];
            const Rect& w = g.wave[i];
            drawPlay(gfx, v, side, b);
            drawText(gfx, {TextStyle::Side, kPearl}, autoLabel(side), b.right() + kPlayGap, g.sideBaseline);
            const std::vector<float>& p = i ? v.after : v.before;
            const float pitch = w.w / float(std::max<size_t>(1, p.size()));
            const bool head = v.headOn == side && v.head > 0.f;
            for (size_t k = 0; k < p.size(); ++k) {
                const bool played = head && float(k) / float(p.size()) < v.head;
                const std::uint32_t ink = i ? (played || !head ? kAccent : kAhead) : played ? kAccent : kUnlit;
                bar(gfx, w, pitch, k, p[k] * w.h * gain, ink);
            }
            if (head) {
                const float x = std::round(w.x + w.w * v.head);
                const D2D1_RECT_F line{x, w.y + w.h * 0.1f, x + 2.f, w.y + w.h * 0.9f};
                dc->FillRectangle(&line, gfx.brush(kPearl));
            }
            drawText(gfx, kSmall, i ? v.afterLine : v.beforeLine, w.x, g.lineBaseline);
        }
        if (!v.note.empty()) drawText(gfx, kSmall, v.note, g.map[AutoButton::Undo].right() + kS5, g.footBaseline);
    } else {
        const bool refused = v.stage == AutoStage::Refused;
        size_t letters = 0;
        for (const std::wstring& line : g.lines) letters += line.size();
        float lit = refused ? 1e9f : v.read * float(letters);  // letters read so far
        for (size_t i = 0; i < g.lines.size(); ++i) {
            const std::wstring& line = g.lines[i];
            const float y = g.firstBaseline + g.leading * float(i);
            for (size_t at = 0; at < line.size();) {
                const size_t end = std::min(line.find(L' ', at), line.size());
                const std::wstring word = line.substr(at, end - at);
                // A word lights up as it is said.
                const float t = std::clamp((lit - float(at)) / float(word.size()), 0.f, 1.f);
                TextRun run = kRead;
                run.color = mix(kUnlit, kPearl, t);
                const float x = textWidth(gfx, run, line.substr(0, end)) - textWidth(gfx, run, word);
                drawText(gfx, run, word, kS7 + x, y);
                at = end + 1;
            }
            lit -= float(line.size());
        }
        if (refused) {
            for (size_t i = 0; i < g.body.size(); ++i)
                drawText(gfx, kSmall, g.body[i], kS7, g.bodyBaseline + kBodyLeading * float(i));
        } else {
            const Rect& w = g.wave[0];
            const float pitch = w.w / float(AutoFlow::kBars);
            for (size_t k = 0; k < AutoFlow::kBars; ++k) {
                if (k < v.live.size())
                    bar(gfx, w, pitch, k, v.live[k] * w.h * v.liveGain, kAccent);
                else
                    bar(gfx, w, pitch, k, 2.f, kLine);
            }
            drawText(gfx, kSmall, v.stage == AutoStage::Working ? str::kAutoWorking : str::kAutoFoot, kS7, g.footBaseline);
        }
    }
    for (const AutoButton b : {AutoButton::Stop, AutoButton::Undo, AutoButton::Save, AutoButton::Keep, AutoButton::Close,
                               AutoButton::Again})
        drawButton(gfx, l, v, b, g.map[b]);
    if (const Rect& f = g.map[v.focus]; v.focusVisible && v.focus != AutoButton::None && f.w > 0.f)
        dc->DrawRoundedRectangle(round(f, 4.f), gfx.brush(kMist, 0.7f), 1.5f);
}

}  // namespace om::ui
