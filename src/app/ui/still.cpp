#include "app/ui/still.h"

#include "app/ui/overlay.h"
#include "app/ui/strings.h"

#include "app/ui/autoscreen.h"
#include "app/ui/draw_util.h"
#include "app/ui/meters.h"
#include "app/ui/titlebar.h"
#include "app/ui/tokens.h"
#include "dsp/presets.h"

#include <wincodec.h>

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <utility>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

// ---- A small JSON reader: just enough for values.json (objects, arrays, numbers, strings, true,
// false, null). Fails on anything malformed rather than guessing.
struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object } type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string string;
    std::vector<Json> array;
    std::vector<std::pair<std::string, Json>> object;

    const Json* get(const char* key) const {
        if (type != Type::Object) return nullptr;
        for (const auto& kv : object)
            if (kv.first == key) return &kv.second;
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : s_(text) {}

    bool parse(Json& out) {
        if (!value(out, 0)) return false;
        skip();
        return pos_ == s_.size();
    }

private:
    static constexpr int kMaxDepth = 32;

    void skip() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\n' || s_[pos_] == '\r' || s_[pos_] == '\t'))
            ++pos_;
    }
    bool literal(const char* word) {
        const std::size_t n = std::strlen(word);
        if (s_.compare(pos_, n, word) != 0) return false;
        pos_ += n;
        return true;
    }
    bool value(Json& v, int depth) {
        if (depth > kMaxDepth) return false;
        skip();
        if (pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') return object(v, depth);
        if (c == '[') return array(v, depth);
        if (c == '"') {
            v.type = Json::Type::String;
            return string(v.string);
        }
        if (literal("true")) {
            v.type = Json::Type::Bool;
            v.boolean = true;
            return true;
        }
        if (literal("false")) {
            v.type = Json::Type::Bool;
            return true;
        }
        if (literal("null")) return true;
        return number(v);
    }
    bool number(Json& v) {
        const char* begin = s_.c_str() + pos_;
        char* end = nullptr;
        v.number = std::strtod(begin, &end);
        if (end == begin || !std::isfinite(v.number)) return false;
        pos_ += std::size_t(end - begin);
        v.type = Json::Type::Number;
        return true;
    }
    bool string(std::string& out) {
        ++pos_;  // opening quote
        while (pos_ < s_.size()) {
            const char c = s_[pos_++];
            if (c == '"') return true;
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= s_.size()) return false;
            const char e = s_[pos_++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    // Basic multilingual plane only; values.json holds plain text.
                    if (pos_ + 4 > s_.size()) return false;
                    unsigned long cp = 0;
                    for (int i = 0; i < 4; ++i) {
                        const char h = s_[pos_ + i];
                        const int d = h >= '0' && h <= '9'   ? h - '0'
                                      : h >= 'a' && h <= 'f' ? h - 'a' + 10
                                      : h >= 'A' && h <= 'F' ? h - 'A' + 10
                                                             : -1;
                        if (d < 0) return false;
                        cp = cp * 16 + unsigned(d);
                    }
                    pos_ += 4;
                    if (cp < 0x80) {
                        out += char(cp);
                    } else if (cp < 0x800) {
                        out += char(0xC0 | (cp >> 6));
                        out += char(0x80 | (cp & 0x3F));
                    } else {
                        out += char(0xE0 | (cp >> 12));
                        out += char(0x80 | ((cp >> 6) & 0x3F));
                        out += char(0x80 | (cp & 0x3F));
                    }
                    break;
                }
                default: return false;
            }
        }
        return false;
    }
    bool array(Json& v, int depth) {
        v.type = Json::Type::Array;
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return true;
        }
        for (;;) {
            Json item;
            if (!value(item, depth + 1)) return false;
            v.array.push_back(std::move(item));
            skip();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == ']') {
                ++pos_;
                return true;
            }
            return false;
        }
    }
    bool object(Json& v, int depth) {
        v.type = Json::Type::Object;
        ++pos_;
        skip();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return true;
        }
        for (;;) {
            skip();
            if (pos_ >= s_.size() || s_[pos_] != '"') return false;
            std::string key;
            if (!string(key)) return false;
            skip();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            Json item;
            if (!value(item, depth + 1)) return false;
            v.object.emplace_back(std::move(key), std::move(item));
            skip();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (s_[pos_] == '}') {
                ++pos_;
                return true;
            }
            return false;
        }
    }

    const std::string& s_;
    std::size_t pos_ = 0;
};

std::wstring widen(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(std::size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), int(utf8.size()), w.data(), n);
    return w;
}

bool readFile(const std::wstring& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return !f.bad();
}

bool number(const Json* j, double& out) {
    if (!j || j->type != Json::Type::Number) return false;
    out = j->number;
    return true;
}

bool numbers(const Json* j, std::vector<float>& out) {
    if (!j || j->type != Json::Type::Array) return false;
    out.clear();
    for (const Json& v : j->array) {
        if (v.type != Json::Type::Number) return false;
        out.push_back(float(v.number));
    }
    return true;
}

std::wstring joinPath(const std::wstring& dir, const std::wstring& name) {
    if (dir.empty()) return name;
    const wchar_t last = dir.back();
    return (last == L'\\' || last == L'/') ? dir + name : dir + L'\\' + name;
}

std::wstring hresultText(const wchar_t* what, HRESULT hr) {
    wchar_t buf[32];
    std::swprintf(buf, 32, L" (hr=0x%08lX)", static_cast<unsigned long>(hr));
    return std::wstring(what) + buf;
}

// COM for WIC on this thread; leaves an apartment the caller already entered alone.
class ComScope {
public:
    ComScope() : hr_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComScope() {
        if (SUCCEEDED(hr_)) CoUninitialize();
    }
    // RPC_E_CHANGED_MODE: the thread is already in another apartment, where WIC works too.
    bool ok() const { return SUCCEEDED(hr_) || hr_ == RPC_E_CHANGED_MODE; }
    HRESULT hr() const { return hr_; }

private:
    HRESULT hr_;
};

void setError(std::wstring* error, std::wstring text) {
    if (error) *error = std::move(text);
}

}  // namespace

void drawScreen(Gfx& gfx, const Layout& l, const ScreenState& s, const ScreenExtras& x) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    // .app { background: radial-gradient(120% 80% at 50% 108%, var(--ink-3) 0%, var(--ink) 64%) }
    const GradientStop bg[] = {{0.f, kInk3, 1.f}, {0.64f, kInk, 1.f}};
    if (auto brush = radialGradient(gfx, {l.width / 2.f, 1.08f * l.height}, 1.2f * l.width, 0.8f * l.height, bg,
                                    UINT32(std::size(bg)))) {
        const D2D1_RECT_F all{0.f, 0.f, l.width, l.height};
        dc->FillRectangle(&all, brush.Get());
    } else {
        dc->Clear(color(kInk));
    }

    if (x.rail) {
        x.rail->draw(gfx, l.width, x.maximized);
    } else {
        TitleBar rail;
        rail.draw(gfx, l.width, false);
    }
    drawTopBar(gfx, l, s.top);
    if (s.autoView.stage != AutoStage::Off) return drawAuto(gfx, l, s.autoView);
    drawVoiceprint(gfx, l.print, s.waterfall, s.params, s.activeBand, s.fs, x.cache, s.hoverBand);
    drawMeter(gfx, l.meterIn, str::kMeterIn, s.inRmsDb, s.inPeakDb);
    drawMeter(gfx, l.meterOut, str::kMeterOut, s.outRmsDb, s.outPeakDb);
    drawChainRow(gfx, l, s.params, s.readout, s.fs, s.hotStage);
    drawVoiceMenu(gfx, l, s.top, s.menu);
}

bool loadFixture(const std::wstring& dir, ScreenState& out, std::wstring& error) {
    std::string text;
    const std::wstring valuesPath = joinPath(dir, L"values.json");
    if (!readFile(valuesPath, text)) {
        error = L"cannot read " + valuesPath;
        return false;
    }
    Json root;
    if (!JsonParser(text).parse(root) || root.type != Json::Type::Object) {
        error = valuesPath + L" is not valid JSON";
        return false;
    }

    ScreenState s;
    const Json* spec = root.get("spectrogram");
    const Json* file = spec ? spec->get("file") : nullptr;
    double frames = 0, bins = 0;
    if (!file || file->type != Json::Type::String || !number(spec->get("frames"), frames) ||
        !number(spec->get("bins"), bins) || frames < 2 || bins < 1 || frames > 4096 || bins > 4096) {
        error = L"values.json: spectrogram needs file, frames >= 2 and bins >= 1";
        return false;
    }
    std::string raw;
    const std::wstring specPath = joinPath(dir, widen(file->string));
    if (!readFile(specPath, raw)) {
        error = L"cannot read " + specPath;
        return false;
    }
    const std::size_t count = std::size_t(frames) * std::size_t(bins);
    if (raw.size() != count * sizeof(float)) {
        error = specPath + L": size does not match frames x bins float32";
        return false;
    }
    s.waterfall.frames = int(frames);
    s.waterfall.bins = int(bins);
    s.waterfall.db.resize(count);
    std::memcpy(s.waterfall.db.data(), raw.data(), raw.size());  // little-endian float32, like x64

    const Json* mic = root.get("mic");
    const Json* preset = root.get("preset");
    const Json* edited = root.get("edited");
    double active = -1;
    if (!mic || mic->type != Json::Type::String || !preset || preset->type != Json::Type::String || !edited ||
        edited->type != Json::Type::Bool || !number(root.get("activeBand"), active)) {
        error = L"values.json: needs mic, preset, edited and activeBand";
        return false;
    }
    s.top.micName = widen(mic->string);
    s.activeBand = int(active);
    s.top.edited = s.menu.edited = edited->boolean;
    const dsp::Voice voices[] = {dsp::Voice::Broadcast, dsp::Voice::PodcastWarm, dsp::Voice::SingerAir,
                                 dsp::Voice::GamingClear, dsp::Voice::Flat, dsp::Voice::Everyday,
                                 dsp::Voice::Rap, dsp::Voice::LateNight};
    for (int i = 0; i < int(std::size(voices)); ++i) {
        s.menu.names.push_back(widen(dsp::voiceName(voices[i])));
        if (preset->string == dsp::voiceName(voices[i])) {
            s.menu.selected = i;
            s.top.voiceName = s.menu.names.back();
            s.params = dsp::preset(voices[i]);
        }
    }
    if (s.menu.selected < 0) {
        error = L"values.json: unknown preset " + widen(preset->string);
        return false;
    }

    const Json* meters = root.get("meters");
    const Json* now = root.get("now");
    const Json* levels = root.get("levels");
    double inRms, inPeak, outRms, outPeak, gate, ess, comp, lim;
    if (!meters || !now || !levels || !number(meters->get("inRms"), inRms) || !number(meters->get("inPeak"), inPeak) ||
        !number(meters->get("outRms"), outRms) || !number(meters->get("outPeak"), outPeak) ||
        !number(now->get("gate"), gate) || !number(now->get("deesserDeep"), ess) ||
        !number(now->get("compressor"), comp) || !number(now->get("limiterDeep"), lim) ||
        !numbers(levels->get("in"), s.readout.inLevels) || !numbers(levels->get("outPeak"), s.readout.outPeaks)) {
        error = L"values.json: needs meters (inRms, inPeak, outRms, outPeak), now (gate, deesserDeep, compressor, "
                L"limiterDeep) and levels (in, outPeak)";
        return false;
    }
    s.inRmsDb = float(inRms);
    s.inPeakDb = float(inPeak);
    s.outRmsDb = float(outRms);
    s.outPeakDb = float(outPeak);
    s.readout.gateNowDb = float(gate);
    s.readout.deesserDeepDb = float(ess);
    s.readout.compressorNowDb = float(comp);
    s.readout.limiterDeepDb = float(lim);
    s.readout.outPeakDb = float(outPeak);
    out = std::move(s);
    return true;
}

// While no audio comes from this mic's OpenMic filter, a line waits along the print's bottom edge,
// where new sound enters, broken by a capsule glyph and the one thing to do.
void drawPowerOffVeil(Gfx& gfx, const Layout& l) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const D2D1_RECT_F r{0.f, l.top.bottom(), l.width, l.height};
    dc->FillRectangle(&r, gfx.brush(kInk, 0.5f));
}

void drawNotHearing(Gfx& gfx, const Layout& layout, const wchar_t* message) {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const PrintMap pm = PrintMap::of(layout.print);
    const float ox = layout.print.x, y = layout.print.y + pm.height - 1.5f;
    const wchar_t* msg = message;
    const TextRun run{TextStyle::Button, kPearl};
    const float tw = textWidth(gfx, run, msg), cx = ox + pm.width / 2.f, gap = tw / 2.f + 40.f;

    // Two hairlines fading out from the message, from 110 Hz to 90 DIP short of the right edge.
    const struct {
        float x0, x1, a0, a1;
    } lines[] = {{ox + pm.x(110.0), cx - gap, 0.f, 0.7f}, {cx + gap, ox + pm.width - 90.f, 0.7f, 0.f}};
    for (const auto& ln : lines) {
        if (ln.x1 - ln.x0 < 24.f) continue;  // a stub would read as a glitch, not a line
        const GradientStop stops[] = {{0.f, kAccent, ln.a0}, {1.f, kAccent, ln.a1}};
        if (auto fade = linearGradient(gfx, {ln.x0, y}, {ln.x1, y}, stops, UINT32(std::size(stops))))
            dc->DrawLine({ln.x0, y}, {ln.x1, y}, fade.Get(), 1.5f);
    }

    // The capsule: a rounded 8 x 12 body over a stand arc, 1.6 DIP accent strokes.
    const float gx = cx - tw / 2.f - 14.f;
    ID2D1SolidColorBrush* accent = gfx.brush(kAccent);
    dc->DrawRoundedRectangle({{gx - 4.f, y - 9.f, gx + 4.f, y + 3.f}, 4.f, 4.f}, accent, 1.6f);
    Microsoft::WRL::ComPtr<ID2D1PathGeometry> stand;
    Microsoft::WRL::ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(gfx.d2d()->CreatePathGeometry(&stand)) && SUCCEEDED(stand->Open(&sink))) {
        constexpr float kPi = 3.14159265f, r = 6.5f;
        const float a0 = 0.15f * kPi, a1 = 0.85f * kPi;
        sink->BeginFigure({gx + r * std::cos(a0), y + 1.f + r * std::sin(a0)}, D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc({{gx + r * std::cos(a1), y + 1.f + r * std::sin(a1)}, {r, r}, 0.f, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                      D2D1_ARC_SIZE_SMALL});
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        if (SUCCEEDED(sink->Close())) dc->DrawGeometry(stand.Get(), accent, 1.6f);
    }
    drawText(gfx, run, msg, cx - tw / 2.f + 2.f, y);
}

bool renderStill(const StillOptions& opt, Image& out, std::wstring* error) {
    if (!(opt.widthDip >= 1.f) || !(opt.heightDip >= 1.f) || !(opt.scale > 0.f) || opt.widthDip * opt.scale > 16384.f ||
        opt.heightDip * opt.scale > 16384.f) {
        setError(error, L"bad still size or scale");
        return false;
    }
    ScreenState state;
    std::wstring why;
    if (!loadFixture(opt.fixtureDir, state, why)) {
        setError(error, why);
        return false;
    }

    const UINT w = UINT(std::lround(opt.widthDip * opt.scale)), h = UINT(std::lround(opt.heightDip * opt.scale));
    Gfx gfx;
    if (!gfx.initOffscreen(w, h, 96.f * opt.scale, opt.forceWarp)) {
        setError(error, hresultText(L"graphics init failed", gfx.deviceError()));
        return false;
    }
    const Layout layout = computeLayout(opt.widthDip, opt.heightDip, opt.scale);
    if (opt.menu.kind == MenuKind::Mic) state.top.hot = TopHot::Mic;
    if (opt.adjust) opt.adjust(state);
    gfx.dc()->BeginDraw();
    drawScreen(gfx, layout, state);
    const bool plain = state.autoView.stage == AutoStage::Off;
    if (plain && !state.top.powerOn) drawPowerOffVeil(gfx, layout);
    if (plain && !state.readout.hearing) drawNotHearing(gfx, layout, opt.notHearing ? opt.notHearing : str::kNotHearing);
    if (opt.updateButton) {
        TitleBar rail;
        rail.showUpdate(true);
        rail.drawUpdate(gfx, layout.width, layout.scale, opt.updateHot);
        rail.drawMore(gfx, layout.width, opt.menu.kind == MenuKind::App);
    }
    drawOverlay(gfx, layout, state.top, opt.menu, opt.sheet, opt.sheetHot, opt.caret, 0.6);
    gfx.present();
    if (FAILED(gfx.lastPresentResult())) {
        setError(error, hresultText(L"drawing failed", gfx.lastPresentResult()));
        return false;
    }
    std::vector<std::uint8_t> bgra;
    UINT pw = 0, ph = 0;
    const HRESULT hr = gfx.readPixels(bgra, pw, ph);
    if (FAILED(hr)) {
        setError(error, hresultText(L"reading the frame failed", hr));
        return false;
    }
    out.width = pw;
    out.height = ph;
    out.warp = gfx.usingWarp();
    out.rgb.resize(std::size_t(pw) * ph * 3);
    for (std::size_t i = 0, n = std::size_t(pw) * ph; i < n; ++i) {
        // The background is opaque, so the premultiplied colour is the colour.
        out.rgb[i * 3 + 0] = bgra[i * 4 + 2];
        out.rgb[i * 3 + 1] = bgra[i * 4 + 1];
        out.rgb[i * 3 + 2] = bgra[i * 4 + 0];
    }
    return true;
}

bool renderStill(const StillOptions& opt, const std::wstring& outPng, std::wstring* error) {
    Image image;
    return renderStill(opt, image, error) && writePng(outPng, image, error);
}

bool writePng(const std::wstring& path, const Image& image, std::wstring* error) {
    if (image.width == 0 || image.height == 0 || image.rgb.size() != std::size_t(image.width) * image.height * 3) {
        setError(error, L"empty image");
        return false;
    }
    ComScope com;
    if (!com.ok()) {
        setError(error, hresultText(L"COM init failed", com.hr()));
        return false;
    }
    std::vector<std::uint8_t> bgr(image.rgb.size());
    for (std::size_t i = 0; i < bgr.size(); i += 3) {
        bgr[i] = image.rgb[i + 2];
        bgr[i + 1] = image.rgb[i + 1];
        bgr[i + 2] = image.rgb[i];
    }
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr)) hr = wic->CreateStream(&stream);
    if (SUCCEEDED(hr)) hr = stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE);
    if (SUCCEEDED(hr)) hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (SUCCEEDED(hr)) hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (SUCCEEDED(hr)) hr = encoder->CreateNewFrame(&frame, &props);
    if (SUCCEEDED(hr)) hr = frame->Initialize(props.Get());
    if (SUCCEEDED(hr)) hr = frame->SetSize(image.width, image.height);
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&format);
    if (SUCCEEDED(hr) && format != GUID_WICPixelFormat24bppBGR) hr = WINCODEC_ERR_UNSUPPORTEDPIXELFORMAT;
    if (SUCCEEDED(hr))
        hr = frame->WritePixels(image.height, image.width * 3, UINT(bgr.size()), bgr.data());
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) hr = encoder->Commit();
    if (FAILED(hr)) {
        setError(error, hresultText((L"writing " + path + L" failed").c_str(), hr));
        return false;
    }
    return true;
}

bool readPng(const std::wstring& path, Image& out, std::wstring* error) {
    ComScope com;
    if (!com.ok()) {
        setError(error, hresultText(L"COM init failed", com.hr()));
        return false;
    }
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    UINT w = 0, h = 0;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (SUCCEEDED(hr))
        hr = wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand,
                                            &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = wic->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr))
        hr = conv->Initialize(frame.Get(), GUID_WICPixelFormat24bppBGR, WICBitmapDitherTypeNone, nullptr, 0.0,
                              WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr)) hr = conv->GetSize(&w, &h);
    std::vector<std::uint8_t> bgr;
    if (SUCCEEDED(hr)) {
        bgr.resize(std::size_t(w) * h * 3);
        hr = conv->CopyPixels(nullptr, w * 3, UINT(bgr.size()), bgr.data());
    }
    if (FAILED(hr)) {
        setError(error, hresultText((L"reading " + path + L" failed").c_str(), hr));
        return false;
    }
    out.width = w;
    out.height = h;
    out.rgb.resize(bgr.size());
    for (std::size_t i = 0; i < bgr.size(); i += 3) {
        out.rgb[i] = bgr[i + 2];
        out.rgb[i + 1] = bgr[i + 1];
        out.rgb[i + 2] = bgr[i];
    }
    return true;
}

}  // namespace om::ui
