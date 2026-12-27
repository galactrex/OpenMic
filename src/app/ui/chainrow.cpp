#include "app/ui/chainrow.h"

#include "app/ui/draw_util.h"
#include "app/ui/strings.h"
#include "app/ui/tokens.h"
#include "dsp/eq.h"

#include <d2d1_1helper.h>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <string>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr std::uint32_t kWashTop = 0x5884DC, kWashFoot = 0x3A68C4;    // under a curve
constexpr std::uint32_t kLevel = 0x7FA2E4, kLevelShut = 0x2B3F78;     // the voice; what the gate shuts out
constexpr std::uint32_t kTrack = 0x101C3C, kFillFoot = 0x24407F;      // the fader
constexpr std::uint32_t kCapHi = 0x3B4F8E, kCapLo = 0x1B2A58, kCapEdge = 0x4A5F9E;
constexpr float kKnobR = 6.f;
constexpr float kBarPitch = 5.f, kBar = 3.f;
constexpr float kDashes[] = {3.f / 1.2f, 5.f / 1.2f};  // [3, 5] px, in stroke widths

// One stage's picture. The canvas is W x H with its origin at the picture's top left.
class Face {
public:
    Face(Gfx& gfx, float w, float h) : g_(gfx), dc_(gfx.dc()), W(w), H(h) {}

    // Where the rumble cut starts to take away, and how steeply.
    void rumble(const dsp::ChainParams& p, double fs) {
        dsp::ChainParams cut = p;
        for (dsp::BandParams& b : cut.bands) b.type = dsp::BandType::Off;
        const auto X = [&](double f) { return W * float(std::log(f / 20.0) / std::log(20.0)); };
        const auto Y = [&](double f) {
            return std::min(H + 4.f, 18.f - float(dsp::EqStage::curveDb(cut, f, fs)) / 40.f * (H - 18.f));
        };
        std::vector<D2D1_POINT_2F> line;
        for (float x = 0.f; x < W + 2.f; x += 2.f) line.push_back({x, Y(20.0 * std::pow(20.0, double(x / W)))});
        wash(line);
        curve(line);
        const float x = inside(X(p.rumbleHz));
        dot(x, Y(20.0 * std::pow(20.0, double(x / W))));
    }

    // The voice, and the line it has to cross.
    void gate(const dsp::ChainParams& p, const ChainReadout& now) {
        const auto Y = [&](float db) { return H * (1.f - (db + 70.f) / 65.f); };
        bars(now.inLevels, now.levelPhase, Y, p.gateThreshDb);
        rule(Y(p.gateThreshDb));
    }

    // How much is taken out of the "s" sounds, and where.
    void deesser(const dsp::ChainParams& p, float deepDb) {
        const float x0 = W * (0.5f + std::log(p.essFreqHz / 6500.f) / std::log(8.f));
        const float depth = std::max(0.f, -deepDb), px = std::min(15.f * depth, H - 36.f);
        const auto dip = [&](float amount) {
            std::vector<D2D1_POINT_2F> line;
            for (float x = 0.f; x < W + 2.f; x += 2.f) {
                const float u = (x - x0) / (W * 0.15f);
                line.push_back({x, 26.f + amount * std::exp(-u * u)});
            }
            return line;
        };
        const std::vector<D2D1_POINT_2F> line = dip(px);
        wash(line);
        dashed({0.f, 26.f}, {W, 26.f});
        curve(line);
        dot(x0, 26.f + px);
    }

    // Level in against level out.
    void compressor(const dsp::ChainParams& p) {
        const float t = p.compThreshDb, lo = std::min(-50.f, t - 6.f), cut = 1.f - 1.f / std::max(1.f, p.compRatio);
        const auto X = [&](float d) { return W * (d - lo) / -lo; };
        const auto Y = [&](float d) { return H - (d - lo) / -lo * (H - 8.f); };
        const auto out = [&](float d) {
            const float over = d - t;
            if (over <= -3.f) return d;
            if (over >= 3.f) return d - over * cut;
            return d - (over + 3.f) * (over + 3.f) / 12.f * cut;
        };
        std::vector<D2D1_POINT_2F> line;
        for (int i = 0; i <= 100; ++i) {
            const float d = lo * (1.f - float(i) / 100.f);
            line.push_back({X(d), Y(out(d))});
        }
        wash(line);
        dashed({X(t), Y(t)}, {W, Y(0.f)});
        curve(line);
        const float x = inside(X(t));
        dot(x, Y(out(lo * (1.f - x / W))));
    }

    // The peaks, under the ceiling they cannot pass.
    void limiter(const dsp::ChainParams& p, const ChainReadout& now) {
        const auto Y = [&](float db) { return H * (1.f - (db + 36.f) / 40.f); };
        bars(now.outPeaks, now.levelPhase, Y, -1000.f);
        rule(Y(p.limCeilingDb));
    }

    // The output fader.
    void fader(float gainDb) {
        const auto Y = [&](float db) { return 14.f + (12.f - db) / 24.f * (H - 28.f); };
        const float x = W / 2.f, y = Y(gainDb), foot = H - 6.f;
        dc_->FillRoundedRectangle({{x - 4.f, 6.f, x + 4.f, foot}, 4.f, 4.f}, g_.brush(kTrack));
        const GradientStop lit[] = {{0.f, kFillFoot, 1.f}, {1.f, kAccent, 1.f}};
        if (auto b = linearGradient(g_, {0.f, H}, {0.f, 0.f}, lit, UINT32(std::size(lit))); b && foot > y)
            dc_->FillRoundedRectangle({{x - 4.f, y, x + 4.f, foot}, 4.f, 4.f}, b.Get());
        for (const float db : {12.f, 6.f, 0.f, -6.f, -12.f}) {
            const float len = db == 0.f ? 18.f : 10.f, ty = std::round(Y(db));
            const std::uint32_t ink = db == 0.f ? kDim : kEdge;
            dc_->FillRectangle({x + 34.f, ty, x + 34.f + len, ty + 1.f}, g_.brush(ink));
            dc_->FillRectangle({x - 34.f - len, ty, x - 34.f, ty + 1.f}, g_.brush(ink));
        }
        // The cap's shadow: 10 px of blur, 4 px down, as rounded rectangles growing outwards.
        constexpr int kSteps = 8;
        const float a = 1.f - std::pow(0.4f, 1.f / kSteps);
        for (int k = 0; k < kSteps; ++k) {
            const float by = -5.f + 15.f * (float(k) + 0.5f) / kSteps, r = std::max(1.f, 6.f + by);
            dc_->FillRoundedRectangle({{x - 26.f - by, y - 7.f - by, x + 26.f + by, y + 15.f + by}, r, r}, g_.brush(kShadow, a));
        }
        const GradientStop cap[] = {{0.f, kCapHi, 1.f}, {1.f, kCapLo, 1.f}};
        if (auto b = linearGradient(g_, {0.f, y - 11.f}, {0.f, y + 11.f}, cap, UINT32(std::size(cap))))
            dc_->FillRoundedRectangle({{x - 26.f, y - 11.f, x + 26.f, y + 11.f}, 6.f, 6.f}, b.Get());
        dc_->DrawRoundedRectangle({{x - 25.5f, y - 10.5f, x + 25.5f, y + 10.5f}, 6.f, 6.f}, g_.brush(kCapEdge), 1.f);
        dc_->FillRectangle({x - 16.f, y - 1.f, x + 16.f, y + 1.f}, g_.brush(kAccent));
    }

    // The dot of a curve, drawn after its ends have faded so that it never fades with them.
    void top() {
        if (hasDot_) knob(dot_.x, dot_.y);
    }

private:
    float inside(float x) const { return std::clamp(x, kKnobR + 1.f, W - kKnobR - 1.f); }
    void dot(float x, float y) {
        dot_ = {x, y};
        hasDot_ = true;
    }
    ComPtr<ID2D1PathGeometry> path(const std::vector<D2D1_POINT_2F>& pts, bool closeToFoot) {
        ComPtr<ID2D1PathGeometry> geo;
        ComPtr<ID2D1GeometrySink> sink;
        if (pts.size() < 2 || FAILED(g_.d2d()->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return nullptr;
        sink->BeginFigure(pts[0], closeToFoot ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddLines(pts.data() + 1, UINT32(pts.size() - 1));
        if (closeToFoot) {
            sink->AddLine({pts.back().x, H});
            sink->AddLine({pts.front().x, H});
        }
        sink->EndFigure(closeToFoot ? D2D1_FIGURE_END_CLOSED : D2D1_FIGURE_END_OPEN);
        return SUCCEEDED(sink->Close()) ? geo : nullptr;
    }
    void wash(const std::vector<D2D1_POINT_2F>& line) {
        const GradientStop stops[] = {{0.f, kWashTop, 0.62f}, {1.f, kWashFoot, 0.05f}};
        auto b = linearGradient(g_, {0.f, 0.f}, {0.f, H}, stops, UINT32(std::size(stops)));
        auto area = path(line, true);
        if (b && area) dc_->FillGeometry(area.Get(), b.Get());
    }
    void curve(const std::vector<D2D1_POINT_2F>& line) {
        if (auto geo = path(line, false)) dc_->DrawGeometry(geo.Get(), g_.brush(kPearl), 2.f);
    }
    void dashed(D2D1_POINT_2F a, D2D1_POINT_2F b) {
        auto style = strokeStyle(g_, D2D1_CAP_STYLE_FLAT, 10.f, kDashes, UINT32(std::size(kDashes)));
        dc_->DrawLine(a, b, g_.brush(kDim), 1.2f, style.Get());
    }
    void knob(float x, float y) {
        dc_->FillEllipse({{x, y}, kKnobR, kKnobR}, g_.brush(kInk));
        dc_->DrawEllipse({{x, y}, kKnobR, kKnobR}, g_.brush(kPearl), 2.f);
    }
    // A threshold across the picture; one that lies outside it waits at the edge.
    void rule(float y) {
        y = std::clamp(y, kKnobR + 1.f, H - kKnobR - 1.f);
        dc_->DrawLine({0.f, y}, {W, y}, g_.brush(kPearl), 2.f);
        knob(W - 14.f, y);
    }
    // The level of the last seconds, newest at the right, moving left as time passes; a point under
    // `dimBelow` is drawn dim. A point there is no history for yet is a stub, like silence.
    template <class ToY>
    void bars(const std::vector<float>& db, float phase, ToY&& Y, float dimBelow) {
        const int n = int(W / kBarPitch);
        if (n < 1) return;
        const int have = int(db.size());
        for (int i = 0; i <= n; ++i) {  // bar n is the point still filling, coming in at the right
            const int at = have - 1 - (n - i);
            const float v = at >= 0 ? db[size_t(at)] : -200.f;
            const float x = (float(i) - phase) * kBarPitch, y = std::clamp(Y(v), 0.f, H - 2.f);
            const float alpha = 0.35f + 0.65f * std::clamp((float(i) - phase) / float(n), 0.f, 1.f);
            dc_->FillRoundedRectangle({{x, y, x + kBar, H + 3.f}, kBar / 2.f, kBar / 2.f},
                                      g_.brush(v < dimBelow ? kLevelShut : kLevel, alpha));
        }
    }

    Gfx& g_;
    ID2D1DeviceContext* dc_;
    const float W, H;
    D2D1_POINT_2F dot_{};
    bool hasDot_ = false;
};

// Draws one stage's picture in its box, clipped to it. The curves run off both sides, so their
// ends fade out instead of being cut.
template <class Draw>
void drawFace(Gfx& gfx, const Rect& box, float scale, bool fadeEnds, Draw&& draw) {
    ID2D1DeviceContext* dc = gfx.dc();
    // On whole device pixels: the columns are not, and a 3 px bar between two pixels is soft.
    const auto snap = [&](float v) { return std::round(v * scale) / scale; };
    const Rect r{snap(box.x), snap(box.y), snap(box.right()) - snap(box.x), snap(box.bottom()) - snap(box.y)};
    if (r.w <= 40.f || r.h <= 40.f) return;
    D2D1_MATRIX_3X2_F base{};
    dc->GetTransform(&base);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
    dc->PushAxisAlignedClip({0.f, 0.f, r.w, r.h}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const GradientStop ends[] = {{0.f, 0, 0.f}, {0.14f, 0, 1.f}, {0.86f, 0, 1.f}, {1.f, 0, 0.f}};
    ComPtr<ID2D1LinearGradientBrush> mask;
    if (fadeEnds) mask = linearGradient(gfx, {0.f, 0.f}, {r.w, 0.f}, ends, UINT32(std::size(ends)));
    if (mask)
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), 1.f, mask.Get()),
                      nullptr);
    Face face(gfx, r.w, r.h);
    draw(face);
    if (mask) dc->PopLayer();
    face.top();
    dc->PopAxisAlignedClip();
    dc->SetTransform(base);
}

}  // namespace

std::array<std::wstring, 6> chainSubs(const dsp::ChainParams& p, const ChainReadout& now) {
    using namespace str;
    const bool h = now.hearing, silent = h && now.outPeakDb <= kSilentDbfs;
    const auto db = [](const wchar_t* text, float v) { return str::fill(text, L"{n}", signedNum(v, 1)); };
    const auto live = [&](std::wstring text) { return !h ? std::wstring(kWaiting) : silent ? std::wstring(kIdle) : text; };
    return {str::fill(kSlope, L"{n}", std::to_wstring(int(p.rumbleSlope))),
            live(now.gateNowDb > -1.f ? std::wstring(kOpen) : db(kNowDb, now.gateNowDb)),
            live(now.deesserDeepDb > -0.1f ? std::wstring(kNotNeeded) : db(kUpToDb, now.deesserDeepDb)),
            live(db(kNowDb, now.compressorNowDb)),
            live(now.limiterDeepDb > -0.1f ? std::wstring(kNotNeeded) : db(kUpToDb, now.limiterDeepDb)),
            !h ? std::wstring(kNoSignal) : silent ? std::wstring(kSilent) : db(kPeak, now.outPeakDb)};
}

void drawChainRow(Gfx& gfx, const Layout& l, const dsp::ChainParams& p, const ChainReadout& now, double fs, int hotStage) {
    if (!gfx.dc() || l.chain.w <= 0.f || l.chain.h <= 0.f) return;

    drawFace(gfx, l.faces[0], l.scale, true, [&](Face& f) { f.rumble(p, fs); });
    drawFace(gfx, l.faces[1], l.scale, false, [&](Face& f) { f.gate(p, now); });
    drawFace(gfx, l.faces[2], l.scale, true, [&](Face& f) { f.deesser(p, now.hearing ? now.deesserDeepDb : 0.f); });
    drawFace(gfx, l.faces[3], l.scale, true, [&](Face& f) { f.compressor(p); });
    drawFace(gfx, l.faces[4], l.scale, false, [&](Face& f) { f.limiter(p, now); });
    drawFace(gfx, l.faces[5], l.scale, false, [&](Face& f) { f.fader(p.outGainDb); });

    using namespace str;
    const std::array<std::wstring, 6> subs = chainSubs(p, now);
    const struct {
        std::wstring value;
        const wchar_t* unit;
    } values[kStageCount] = {
        {shortNum(p.rumbleHz), kUnitHz},
        {signedNum(p.gateThreshDb, 0), kUnitDb},
        {fixedNum(p.essFreqHz / 1000.0, 1), kUnitKHz},
        {shortNum(p.compRatio) + L":1", L""},
        {signedNum(p.limCeilingDb, 1), kUnitDbfs},
        {signedNum(p.outGainDb, 1), kUnitDb},
    };
    for (int i = 0; i < kStageCount; ++i) {
        const Rect& f = l.faces[size_t(i)];
        const StageRows rows = stageRows(f, l.scale);
        drawText(gfx, {TextStyle::StageTitle, i == hotStage ? kPearl : kMist}, kStageTitles[i], f.x, rows.nameBaseline);
        // The value and its unit end at the picture's right edge, on the name's baseline.
        float right = f.right();
        if (*values[i].unit) right -= drawText(gfx, {TextStyle::StageUnit, kMist}, values[i].unit, right, rows.nameBaseline, Align::Right);
        drawText(gfx, {TextStyle::StageValue, kPearl}, values[i].value, right - kS1, rows.nameBaseline, Align::Right);
        drawText(gfx, {TextStyle::StageSub, kDim}, subs[size_t(i)], f.x, rows.subBaseline);
    }
}

}  // namespace om::ui
