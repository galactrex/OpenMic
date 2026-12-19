#include "dsp/params.h"

namespace om::dsp {

namespace {

// NaN fails the first comparison and lands on lo.
float pin(float v, float lo, float hi) {
    if (!(v >= lo)) return lo;
    if (v > hi) return hi;
    return v;
}

}  // namespace

ChainParams clamp(const ChainParams& in) {
    ChainParams p = in;
    p.rumbleHz = pin(p.rumbleHz, 20.0f, 200.0f);
    p.rumbleSlope = p.rumbleSlope < 18 ? 12 : 24;
    p.gateThreshDb = pin(p.gateThreshDb, -90.0f, 0.0f);
    p.gateRangeDb = pin(p.gateRangeDb, -80.0f, 0.0f);
    for (BandParams& b : p.bands) {
        if (static_cast<uint8_t>(b.type) > static_cast<uint8_t>(BandType::HighCut)) b.type = BandType::Off;
        b.freqHz = pin(b.freqHz, 20.0f, 20000.0f);
        b.gainDb = pin(b.gainDb, -18.0f, 18.0f);
        b.q = pin(b.q, 0.1f, 10.0f);
        b.label[sizeof(b.label) - 1] = '\0';
    }
    p.essFreqHz = pin(p.essFreqHz, 4000.0f, 10000.0f);
    p.essThreshDb = pin(p.essThreshDb, -60.0f, 0.0f);
    p.compThreshDb = pin(p.compThreshDb, -60.0f, 0.0f);
    p.compRatio = pin(p.compRatio, 1.0f, 20.0f);
    p.compAttackMs = pin(p.compAttackMs, 0.1f, 100.0f);
    p.compReleaseMs = pin(p.compReleaseMs, 20.0f, 2000.0f);
    p.limCeilingDb = pin(p.limCeilingDb, -12.0f, 0.0f);
    p.outGainDb = pin(p.outGainDb, -12.0f, 12.0f);
    return p;
}

}  // namespace om::dsp
