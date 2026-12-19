#pragma once
// The voiceprint field of concept B: drawPrint() in design/concepts/b-voiceprint.html, step by
// step. A feathered spectrogram waterfall, faint frequency and dB scales, the EQ curve of the
// settings (computed by EqStage::curveDb, the same maths the audio runs), band handles with
// labels and the rumble-cut shade.
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "dsp/params.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace om::ui {

// A spectrogram in dB, frames x bins, row t = frame t (oldest first, newest drawn at the bottom),
// bins log-spaced from fMin to fMax.
struct Waterfall {
    int frames = 0;
    int bins = 0;
    std::vector<float> db;
    // Changes whenever db does; a VoiceprintCache rebuilds its layer only then.
    std::uint64_t version = 0;
};

// The waterfall layer's device objects (bitmaps, blur, masks) kept between frames, so a live
// window rebuilds the feathered image only when a new row arrives or the size, scale or device
// changes. One per window; drawing without one builds everything for that draw.
class VoiceprintCache {
public:
    VoiceprintCache();
    ~VoiceprintCache();
    VoiceprintCache(const VoiceprintCache&) = delete;
    VoiceprintCache& operator=(const VoiceprintCache&) = delete;
    // How often the layer has been built: for tests and the idle-CPU check.
    unsigned layerBuilds() const { return builds_; }
    void reset();

    struct Parts;  // voiceprint.cpp
    Parts& parts() { return *parts_; }
    void countBuild() { ++builds_; }

private:
    std::unique_ptr<Parts> parts_;
    unsigned builds_ = 0;
};

// Where drawPrint() puts a frequency and a gain inside the print canvas, and the way back (what a
// handle drag uses). The plot is the canvas minus the scales: padR 66 on the right, padB 30 below.
struct PrintMap {
    float width = 0.f, height = 0.f;  // FW, FH
    static PrintMap of(const Rect& printRect);
    float x(double freqHz) const;   // X(f) = FW * ln(f / 30) / ln(16000 / 30)
    float y(double gainDb) const;   // Y(d) = FH * (0.5 - d / 24) * 0.9 + FH * 0.05
    double freqAt(float x) const;
    double gainAt(float y) const;
};

// A band handle's centre inside the print canvas: on the EQ curve at the band's frequency.
struct HandlePoint {
    float x, y;
};
HandlePoint handlePoint(const PrintMap&, const dsp::ChainParams&, int band, double fs);

// rect is the print canvas (.print); fs is the sample rate the curve is evaluated at.
// activeBand is the band index drawn as the one being dragged (the accent, with its readout); -1 = none.
// hoverBand: a handle under the pointer, drawn a little larger with a pearl label; -1 = none.
void drawVoiceprint(Gfx&, const Rect& rect, const Waterfall&, const dsp::ChainParams&, int activeBand, double fs,
                    VoiceprintCache* cache = nullptr, int hoverBand = -1);

// The waterfall's colour and alpha for one sample, as drawPrint() fills its ImageData: age 0 is
// the newest row, 1 the oldest. Exposed for the tests. Returns 0xAARRGGBB, not premultiplied.
std::uint32_t waterfallPixel(float db, float age);

}  // namespace om::ui
