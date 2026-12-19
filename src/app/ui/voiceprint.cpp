#include "app/ui/voiceprint.h"
#include "app/ui/strings.h"

#include "app/ui/draw_util.h"
#include "app/ui/tokens.h"
#include "dsp/eq.h"

#include <d2d1_1helper.h>
#include <d2d1effects.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <string>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

// drawPrint(): const fMin = 30, fMax = 16000, padB = 30, padR = 66
constexpr double kFMin = 30.0, kFMax = 16000.0;
constexpr float kPadB = 30.f, kPadR = 66.f;
// The dB scale: dbR = 12, Y = d => FH * (0.5 - d / (2 * dbR)) * 0.9 + FH * 0.05
constexpr float kDbRange = 12.f;
constexpr int kCurvePoints = 500;   // N = 500
constexpr float kCurveFloorDb = -14.f;
constexpr std::uint32_t kActiveRing = kAccent;  // the active handle's ring, a literal in drawPrint()

// Uint8ClampedArray stores a number rounded half to even after clamping.
std::uint8_t clampByte(double v) {
    if (!(v > 0.0)) return 0;
    if (v >= 255.0) return 255;
    const double f = std::floor(v), r = v - f;
    double out = f;
    if (r > 0.5 || (r == 0.5 && std::fmod(f, 2.0) != 0.0)) out = f + 1.0;
    return std::uint8_t(out);
}

// Skia's premultiply (SkMulDiv255Round), as putImageData stores the pixels.
std::uint8_t premul(std::uint8_t c, std::uint8_t a) {
    const unsigned p = unsigned(c) * a + 128;
    return std::uint8_t((p + (p >> 8)) >> 8);
}

std::wstring widen(const char* s, std::size_t max) {
    std::wstring w;
    for (std::size_t i = 0; i < max && s[i]; ++i) w += wchar_t(static_cast<unsigned char>(s[i]));
    return w;
}

// Restores the target, DPI and transform the waterfall pass changes.
struct TargetScope {
    ID2D1DeviceContext* dc;
    ComPtr<ID2D1Image> target;
    float dpiX = 96.f, dpiY = 96.f;
    D2D1_MATRIX_3X2_F transform{};
    explicit TargetScope(ID2D1DeviceContext* c) : dc(c) {
        dc->GetTarget(&target);
        dc->GetDpi(&dpiX, &dpiY);
        dc->GetTransform(&transform);
    }
    ~TargetScope() {
        dc->SetTarget(target.Get());
        dc->SetDpi(dpiX, dpiY);
        dc->SetTransform(transform);
    }
};

}  // namespace

struct VoiceprintCache::Parts {
    // What the objects below were made for; any change makes them again.
    ComPtr<ID2D1DeviceContext> dc;
    UINT Lw = 0, Lh = 0;
    int frames = 0, bins = 0;
    float dpr = 0.f, maskLeft = -1.f, maskRight = -1.f;
    ComPtr<ID2D1Bitmap1> image, scaled, layer;
    ComPtr<ID2D1Effect> blur;
    ComPtr<ID2D1LinearGradientBrush> mh, mv;
    // What the layer holds now.
    bool built = false;
    std::uint64_t version = 0;
};

VoiceprintCache::VoiceprintCache() : parts_(std::make_unique<Parts>()) {}
VoiceprintCache::~VoiceprintCache() = default;
void VoiceprintCache::reset() { *parts_ = Parts{}; }

namespace {

// The feathered waterfall layer (L in drawPrint()), Lw x Lh device pixels: the 420 x 150 image
// scaled with high-quality cubic, blurred by 0.35 device-pixel-ratio, then multiplied by the
// horizontal and the vertical mask. The device objects live in c and are made again only when
// the device, size, scale or masks change; the passes run again only when the waterfall's
// version changes (or nothing was built yet). Returns null if any device step fails.
ID2D1Bitmap1* waterfallLayer(Gfx& gfx, const Waterfall& wf, UINT Lw, UINT Lh, float dpr, float maskLeft,
                             float maskRight, VoiceprintCache::Parts& c, bool& rebuilt) {
    rebuilt = false;
    ID2D1DeviceContext* dc = gfx.dc();
    if (wf.frames < 2 || wf.bins < 1 || wf.db.size() != std::size_t(wf.frames) * wf.bins || Lw == 0 || Lh == 0)
        return nullptr;

    if (c.dc.Get() != dc || c.Lw != Lw || c.Lh != Lh || c.dpr != dpr || c.maskLeft != maskLeft ||
        c.maskRight != maskRight || c.frames != wf.frames || c.bins != wf.bins) {
        c = VoiceprintCache::Parts{};
        D2D1_BITMAP_PROPERTIES1 src{};
        src.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
        src.dpiX = src.dpiY = 96.f;
        D2D1_BITMAP_PROPERTIES1 tgt = src;
        tgt.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
        if (FAILED(dc->CreateBitmap({UINT32(wf.bins), UINT32(wf.frames)}, nullptr, 0, &src, &c.image)) ||
            FAILED(dc->CreateBitmap({Lw, Lh}, nullptr, 0, &tgt, &c.scaled)) ||
            FAILED(dc->CreateBitmap({Lw, Lh}, nullptr, 0, &tgt, &c.layer)) ||
            FAILED(dc->CreateEffect(CLSID_D2D1GaussianBlur, &c.blur))) {
            c = VoiceprintCache::Parts{};
            return nullptr;
        }
        // lg.filter = `blur(${0.35 * DPR}px)`: CSS blur() takes the standard deviation.
        c.blur->SetInput(0, c.scaled.Get());
        c.blur->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, 0.35f * dpr);
        c.blur->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_QUALITY);
        c.blur->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
        const GradientStop h[] = {{0.f, 0, 0.f}, {maskLeft, 0, 1.f}, {maskRight, 0, 1.f}, {1.f, 0, 0.f}};
        const GradientStop v[] = {{0.f, 0, 0.f}, {0.3f, 0, 1.f}, {0.97f, 0, 1.f}, {1.f, 0, 0.6f}};
        c.mh = linearGradient(gfx, {0.f, 0.f}, {float(Lw), 0.f}, h, UINT32(std::size(h)));
        c.mv = linearGradient(gfx, {0.f, 0.f}, {0.f, float(Lh)}, v, UINT32(std::size(v)));
        if (!c.mh || !c.mv) {
            c = VoiceprintCache::Parts{};
            return nullptr;
        }
        c.dc = dc;
        c.Lw = Lw;
        c.Lh = Lh;
        c.frames = wf.frames;
        c.bins = wf.bins;
        c.dpr = dpr;
        c.maskLeft = maskLeft;
        c.maskRight = maskRight;
    }
    if (c.built && c.version == wf.version) return c.layer.Get();

    std::vector<std::uint8_t> px(std::size_t(wf.frames) * wf.bins * 4);
    for (int t = 0; t < wf.frames; ++t) {
        const float age = 1.f - float(t) / float(wf.frames - 1);
        for (int b = 0; b < wf.bins; ++b) {
            const std::uint32_t col = waterfallPixel(wf.db[std::size_t(t) * wf.bins + b], age);
            const std::uint8_t a = std::uint8_t(col >> 24);
            std::uint8_t* p = &px[(std::size_t(t) * wf.bins + b) * 4];
            p[0] = premul(std::uint8_t(col), a);
            p[1] = premul(std::uint8_t(col >> 8), a);
            p[2] = premul(std::uint8_t(col >> 16), a);
            p[3] = a;
        }
    }
    if (FAILED(c.image->CopyFromMemory(nullptr, px.data(), UINT32(wf.bins) * 4))) {
        c = VoiceprintCache::Parts{};
        return nullptr;
    }

    {
        // The layer is built in its own pixels (96 DPI: 1 DIP = 1 pixel), like the canvas L.
        TargetScope scope(dc);
        dc->SetDpi(96.f, 96.f);
        dc->SetTransform(D2D1::Matrix3x2F::Identity());

        dc->SetTarget(c.scaled.Get());
        dc->Clear(D2D1::ColorF(0, 0.f));
        // lg.imageSmoothingQuality = 'high'; lg.drawImage(off, 0, 0, L.width, L.height)
        const D2D1_RECT_F dst{0.f, 0.f, float(Lw), float(Lh)};
        dc->DrawBitmap(c.image.Get(), &dst, 1.f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);

        // destination-in with mh, then with mv: two nested opacity layers multiply the same way.
        dc->SetTarget(c.layer.Get());
        dc->Clear(D2D1::ColorF(0, 0.f));
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), 1.f, c.mh.Get()),
                      nullptr);
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                             D2D1::IdentityMatrix(), 1.f, c.mv.Get()),
                      nullptr);
        dc->DrawImage(c.blur.Get());
        dc->PopLayer();
        dc->PopLayer();
    }
    c.built = true;
    c.version = wf.version;
    rebuilt = true;
    return c.layer.Get();
}

}  // namespace

PrintMap PrintMap::of(const Rect& r) { return {r.w - kPadR, r.h - kPadB}; }
float PrintMap::x(double f) const { return float(width * std::log(f / kFMin) / std::log(kFMax / kFMin)); }
float PrintMap::y(double d) const { return float(height * (0.5 - d / (2.0 * kDbRange)) * 0.9 + height * 0.05); }
double PrintMap::freqAt(float px) const {
    return width > 0.f ? kFMin * std::exp(double(px) / width * std::log(kFMax / kFMin)) : kFMin;
}
double PrintMap::gainAt(float py) const {
    return height > 0.f ? (0.5 - (double(py) - height * 0.05) / (height * 0.9)) * 2.0 * kDbRange : 0.0;
}

HandlePoint handlePoint(const PrintMap& map, const dsp::ChainParams& p, int band, double fs) {
    const double f = p.bands[band].freqHz;
    return {map.x(f), map.y(dsp::EqStage::curveDb(p, f, fs))};
}

std::uint32_t waterfallPixel(float db, float age) {
    // const v = (db + 62) / 60; c = cmap(v * (1 - 0.35 * age));
    // alpha = 255 * Math.pow(1 - age, 0.9) * Math.min(1, Math.max(0, v * 1.4))
    const double v = (double(db) + 62.0) / 60.0;
    const Rgb c = cmap(float(v * (1.0 - 0.35 * age)));
    const double a = 255.0 * std::pow(1.0 - age, 0.9) * std::min(1.0, std::max(0.0, v * 1.4));
    return std::uint32_t(clampByte(a)) << 24 | std::uint32_t(clampByte(c.r)) << 16 |
           std::uint32_t(clampByte(c.g)) << 8 | clampByte(c.b);
}

void drawVoiceprint(Gfx& gfx, const Rect& rect, const Waterfall& wf, const dsp::ChainParams& params, int activeBand,
                    double fs, VoiceprintCache* cache, int hoverBand) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const PrintMap map = PrintMap::of(rect);
    const float FW = map.width, FH = map.height;
    if (FW <= 0.f || FH <= 0.f) return;

    D2D1_MATRIX_3X2_F base{};
    dc->GetTransform(&base);
    dc->SetTransform(D2D1::Matrix3x2F::Translation(rect.x, rect.y) * base);

    auto X = [&](double f) { return map.x(f); };
    auto Y = [&](double d) { return map.y(d); };
    auto curve = [&](double f) { return dsp::EqStage::curveDb(params, f, fs); };

    // Waterfall, at the device resolution the canvas would have.
    float dpiX = 96.f, dpiY = 96.f;
    dc->GetDpi(&dpiX, &dpiY);
    const float dpr = dpiX / 96.f;
    const UINT Lw = UINT(std::lround(FW * dpr)), Lh = UINT(std::lround(FH * dpr));
    VoiceprintCache::Parts once;
    bool rebuilt = false;
    if (ID2D1Bitmap1* layer = waterfallLayer(gfx, wf, Lw, Lh, dpr, X(110.0) / FW, 1.f - 90.f / FW,
                                             cache ? cache->parts() : once, rebuilt)) {
        if (rebuilt && cache) cache->countBuild();
        const D2D1_RECT_F dst{0.f, 0.f, FW, FH};
        dc->DrawBitmap(layer, &dst, 1.f, D2D1_INTERPOLATION_MODE_LINEAR, nullptr, nullptr);
    }

    // Frequency axis (bottom), faint.
    const TextRun axis{TextStyle::Axis, kDim};
    const float axisSize = textSpec(TextStyle::Axis).size;
    for (double f : {50.0, 100.0, 200.0, 500.0, 1000.0, 2000.0, 5000.0, 10000.0})
        drawText(gfx, axis, fmtHz(f), X(f), middleBaseline(FH + 17.f, axisSize), Align::Center);

    // dB grid and scale (right): 0 dB solid at 0.28 alpha, the rest dashed [2, 6] at 0.1.
    const float dash[] = {2.f, 6.f};
    auto dashed = strokeStyle(gfx, D2D1_CAP_STYLE_FLAT, 10.f, dash, UINT32(std::size(dash)));
    auto solid = strokeStyle(gfx, D2D1_CAP_STYLE_FLAT, 10.f);
    for (int d : {-12, -6, 0, 6, 12}) {
        const float y = std::floor(Y(d) + 0.5f) + 0.5f;
        dc->DrawLine({0.f, y}, {FW, y}, gfx.brush(kMist, d == 0 ? 0.28f : 0.1f), 1.f,
                     d == 0 ? solid.Get() : dashed.Get());
        std::wstring label = d > 0 ? L"+" : d < 0 ? std::wstring(1, wchar_t(0x2212)) : L"";
        label += std::to_wstring(std::abs(d)) + L" dB";
        drawText(gfx, axis, label, FW + 10.f, middleBaseline(Y(d), axisSize), Align::Left);
    }

    // EQ curve: a 9 px ink glow under a 2.2 px pearl line, clipped to the plot.
    ComPtr<ID2D1PathGeometry> path;
    ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(gfx.d2d()->CreatePathGeometry(&path)) && SUCCEEDED(path->Open(&sink))) {
        for (int i = 0; i <= kCurvePoints; ++i) {
            const double f = kFMin * std::pow(kFMax / kFMin, double(i) / kCurvePoints);
            const D2D1_POINT_2F p{X(f), Y(std::max(double(kCurveFloorDb), curve(f)))};
            if (i == 0)
                sink->BeginFigure(p, D2D1_FIGURE_BEGIN_HOLLOW);
            else
                sink->AddLine(p);
        }
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close())) {
            dc->PushAxisAlignedClip({0.f, 0.f, FW, FH}, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            dc->DrawGeometry(path.Get(), gfx.brush(kInk, 0.55f), 9.f, solid.Get());
            dc->DrawGeometry(path.Get(), gfx.brush(kPearl, 0.95f), 2.2f, solid.Get());
            dc->PopAxisAlignedClip();
        }
    }

    // Band handles with labels; the active band is the accent, larger, and shows its readout.
    const float labelSize = textSpec(TextStyle::BandLabel).size;
    const float readoutSize = textSpec(TextStyle::BandReadout).size;
    for (int i = 0; i < 8; ++i) {
        const dsp::BandParams& b = params.bands[i];
        if (b.type == dsp::BandType::Off) continue;
        const bool active = i == activeBand;
        const auto [x, y] = handlePoint(map, params, i, fs);
        const bool hot = !active && i == hoverBand;
        const float r = active ? 11.f : hot ? 8.5f : 7.f;
        const D2D1_ELLIPSE e{{x, y}, r, r};
        dc->FillEllipse(e, gfx.brush(active ? kAccent : kInk));
        dc->DrawEllipse(e, gfx.brush(active ? kActiveRing : kPearl), 2.f);
        const TextRun label{TextStyle::BandLabel, active ? kAccent : hot ? kPearl : kMist};
        drawText(gfx, label, widen(b.label, sizeof b.label), x, middleBaseline(y - (active ? 24.f : 19.f), labelSize),
                 Align::Center);
        if (active) {
            const std::wstring readout =
                fmtHz(b.freqHz) + L"  " + fmtDb(b.gainDb) + L"  Q " + shortNum(b.q);
            drawText(gfx, {TextStyle::BandReadout, kPearl}, readout, x, middleBaseline(y + 28.f, readoutSize),
                     Align::Center);
        }
    }

    // Rumble cut: the band below the cut is shaded, fading out 40 px above it.
    const float rx = X(params.rumbleHz);
    const GradientStop shade[] = {{0.f, kInk, 0.55f}, {rx / (rx + 40.f), kInk, 0.35f}, {1.f, kInk, 0.f}};
    if (auto rg = linearGradient(gfx, {0.f, 0.f}, {rx + 40.f, 0.f}, shade, UINT32(std::size(shade)))) {
        const D2D1_RECT_F r{0.f, 0.f, rx + 40.f, FH};
        dc->FillRectangle(&r, rg.Get());
    }
    drawText(gfx, axis, str::kRumbleAxis + fmtHz(params.rumbleHz), 6.f, middleBaseline(FH - 14.f, axisSize));

    dc->SetTransform(base);
}

}  // namespace om::ui
