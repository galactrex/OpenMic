#include "app/ui/chainrow.h"

#include "app/ui/draw_util.h"
#include "app/ui/strings.h"
#include "app/ui/tokens.h"

#include <d2d1_1helper.h>

#include <algorithm>
#include <iterator>
#include <string>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr float kDot = 7.f;  // .stage h3 i { width: 7px; height: 7px }

struct Stage {
    std::wstring title, value, unit, sub;
    const std::vector<float>* trace = nullptr;
    float traceMax = 8.f;  // drawTrace(): max = kind === 'gate' ? 18 : 8
};

// drawTrace(): gain reduction hangs down from the top edge, filled with a accent wash, outlined,
// under a faint zero line; the past fades out to the left, and a dot marks the newest value.
void drawTrace(Gfx& gfx, const Rect& r, const std::vector<float>& pts, float max) {
    ID2D1DeviceContext* dc = gfx.dc();
    const std::size_t n = pts.size();
    if (n < 2 || r.w <= 6.f || r.h <= 2.f) return;
    const float W = r.w, H = r.h;
    auto px = [&](std::size_t i) { return float(i) / float(n - 1) * W; };
    auto py = [&](std::size_t i) { return pts[i] / max * (H - 2.f); };

    ComPtr<ID2D1PathGeometry> area, line;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(gfx.d2d()->CreatePathGeometry(&area)) || FAILED(area->Open(&sink))) return;
    sink->BeginFigure({0.f, 0.f}, D2D1_FIGURE_BEGIN_FILLED);
    for (std::size_t i = 0; i < n; ++i) sink->AddLine({px(i), py(i)});
    sink->AddLine({W, 0.f});
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    if (FAILED(sink->Close())) return;
    sink.Reset();
    if (FAILED(gfx.d2d()->CreatePathGeometry(&line)) || FAILED(line->Open(&sink))) return;
    sink->BeginFigure({px(0), py(0)}, D2D1_FIGURE_BEGIN_HOLLOW);
    for (std::size_t i = 1; i < n; ++i) sink->AddLine({px(i), py(i)});
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return;

    D2D1_MATRIX_3X2_F base{};
    dc->GetTransform(&base);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
    // The trace is its own canvas: the outline of a flat (no reduction) stretch sits on y = 0 and
    // only its lower half is inside the canvas.
    dc->PushAxisAlignedClip({0.f, 0.f, W, H}, D2D1_ANTIALIAS_MODE_ALIASED);

    const GradientStop fade[] = {{0.f, 0, 0.f}, {0.3f, 0, 1.f}, {1.f, 0, 1.f}};
    const GradientStop wash[] = {{0.f, kAccent, 0.55f}, {1.f, kAccent, 0.04f}};
    auto fadeBrush = linearGradient(gfx, {0.f, 0.f}, {W, 0.f}, fade, UINT32(std::size(fade)));
    auto washBrush = linearGradient(gfx, {0.f, 0.f}, {0.f, H}, wash, UINT32(std::size(wash)));
    auto stroke = strokeStyle(gfx, D2D1_CAP_STYLE_FLAT, 10.f);
    if (fadeBrush && washBrush) {
        // destination-in with the fade covers everything drawn so far: fill, outline and zero line.
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), 1.f, fadeBrush.Get()),
                      nullptr);
        dc->FillGeometry(area.Get(), washBrush.Get());
        dc->DrawGeometry(line.Get(), gfx.brush(kAccent, 0.9f), 1.2f, stroke.Get());
        // The zero line inherits lineWidth 1.2 from the outline before it.
        dc->DrawLine({0.f, 0.5f}, {W - 6.f, 0.5f}, gfx.brush(kMist, 0.18f), 1.2f, stroke.Get());
        dc->PopLayer();
    }
    const float last = py(n - 1);
    dc->FillEllipse({{W - 3.f, std::max(3.f, last)}, 2.6f, 2.6f}, gfx.brush(kAccent));
    dc->PopAxisAlignedClip();
    dc->SetTransform(base);
}

}  // namespace

std::array<std::wstring, 6> chainSubs(const dsp::ChainParams& p, const ChainReadout& now) {
    using namespace str;
    const bool h = now.hearing, silent = h && now.outPeakDb <= kSilentDbfs;
    auto live = [&](float db) { return !h ? std::wstring(kWaiting) : silent ? std::wstring(kIdle) : str::fill(kNowDb, L"{n}", signedNum(db, 1)); };
    const std::wstring at = signedNum(p.compThreshDb, 0);
    return {str::fill(kSlope, L"{n}", std::to_wstring(int(p.rumbleSlope))),
            str::fill(kGateRange, L"{n}", signedNum(p.gateRangeDb, 0)),
            live(now.deesserNowDb),
            h && !silent ? str::fill(str::fill(kCompAtNow, L"{n}", at), L"{m}", signedNum(now.compressorNowDb, 1)) : str::fill(kCompAt, L"{n}", at),
            live(now.limiterNowDb),
            !h ? std::wstring(kNoSignal) : silent ? std::wstring(kSilent) : str::fill(kPeak, L"{n}", signedNum(now.outPeakDb, 1))};
}

void drawChainRow(Gfx& gfx, const Layout& l, const dsp::ChainParams& p, const ChainReadout& now, int hotStage) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc || l.chain.w <= 0.f || l.chain.h <= 0.f) return;

    // .chain { border-top: 1px solid var(--line) }, .stage + .stage { border-left: 1px solid var(--line) }
    const D2D1_RECT_F rule{l.chain.x, l.chain.y, l.chain.right(), l.chain.y + 1.f};
    dc->FillRectangle(&rule, gfx.brush(kLine));
    for (int i = 0; i < kStageCount; ++i) {
        if (!l.divider[i]) continue;
        const Rect& s = l.stages[i];
        const D2D1_RECT_F r{s.x, s.y, s.x + 1.f, s.bottom()};
        dc->FillRectangle(&r, gfx.brush(kLine));
    }

    // Not hearing: the settings stay, the live parts say they wait (the traces are flat).
    const bool h = now.hearing;
    const std::array<std::wstring, 6> subs = chainSubs(p, now);
    using namespace str;
    const Stage stages[kStageCount] = {
        {kStageTitles[0], shortNum(p.rumbleHz), kUnitHz, subs[0]},
        {kStageTitles[1], signedNum(p.gateThreshDb, 0), kUnitDb, subs[1], &now.traces[0], 18.f},
        {kStageTitles[2], fixedNum(p.essFreqHz / 1000.0, 1), kUnitKHz, subs[2], &now.traces[1]},
        {kStageTitles[3], shortNum(p.compRatio) + L":1", L"", subs[3], &now.traces[2]},
        {kStageTitles[4], signedNum(p.limCeilingDb, 1), kUnitDbfs, subs[4], &now.traces[3]},
        {kStageTitles[5], signedNum(p.outGainDb, 1), kUnitDb, subs[5]},
    };

    for (int i = 0; i < kStageCount; ++i) {
        const Rect& c = l.content[i];
        const StageRows rows = stageRows(c, l.scale);
        const Stage& s = stages[i];
        // h3: the accent dot, var(--s2), the title; the flex row centres the dot on the line box.
        const float lineH = lineBox(textSpec(TextStyle::StageTitle).size, l.scale).height();
        const float dotY = rows.titleTop + (lineH - kDot) / 2.f;
        dc->FillEllipse({{c.x + kDot / 2.f, dotY + kDot / 2.f}, kDot / 2.f, kDot / 2.f}, gfx.brush(kAccent));
        drawText(gfx, {TextStyle::StageTitle, i == hotStage ? kPearl : kMist}, s.title, c.x + kDot + kS2, rows.titleBaseline);

        const float vw = drawText(gfx, {TextStyle::StageValue, kPearl}, s.value, c.x, rows.valueBaseline);
        if (!s.unit.empty())
            drawText(gfx, {TextStyle::StageUnit, kMist}, s.unit, c.x + vw + kS1, rows.valueBaseline);
        drawText(gfx, {TextStyle::StageSub, kDim}, s.sub, c.x, rows.subBaseline);

        if (!s.trace) continue;
        if (!h) {
            static const std::vector<float> flat(2, 0.f);  // no reduction: the zero line and the dot at now
            drawTrace(gfx, rows.trace, flat, s.traceMax);
        } else if (!s.trace->empty()) {
            drawTrace(gfx, rows.trace, *s.trace, s.traceMax);
        }
    }
}

}  // namespace om::ui
