#pragma once
// Rumble cut + 8-band EQ. Realtime rules: setParams() and process() never allocate, lock,
// throw or do I/O. prepare() allocates (all channel state is sized there).
//
// How parameters move:
//  - rumble frequency, band frequency (smoothed in the log domain), gain and Q each go through a
//    20 ms one-pole Smoother. Filter coefficients are redesigned every 32 samples from the
//    smoothed values and interpolated linearly per sample in between (no 32-sample staircase).
//  - A band switching to or from Off, between Bell / LowShelf / HighShelf, glides its gain to or
//    from 0 dB (a 0 dB bell or shelf is an exact identity and is skipped once settled).
//  - Any other type change (including to or from LowCut / HighCut, which have no 0 dB identity)
//    crossfades the band output over 10 ms between the old and the new filter (smoothstep
//    weight). The rumble slope change 12 <-> 24 dB/oct is crossfaded the same way.
//  - A change that arrives while a crossfade is still running is held (at most 10 ms) and applied
//    when it finishes, so the output never has a step.
#include "dsp/biquad.h"
#include "dsp/params.h"
#include "dsp/smoother.h"

#include <vector>

namespace om::dsp {

class EqStage {
public:
    void prepare(double fs, int maxCh);  // non-RT: sizes state
    void setParams(const ChainParams&);  // RT-safe: sets smoother targets only
    void process(double* const* ch, int nCh, int n);  // RT. Before the first setParams: passthrough.
    // The same work in two passes, so the chain can run the gate between the rumble cut and the
    // bands. Each pass keeps its own 32-sample design phase and rumble and band state never touch,
    // so processRumble(n) then processBands(n) equals process(n) bit for bit.
    void processRumble(double* const* ch, int nCh, int n);  // RT
    void processBands(double* const* ch, int nCh, int n);   // RT
    void reset();                        // clears filter state, jumps to the current targets
    // Rumble + bands response of the settled filters (same design() calls as the audio path).
    static double curveDb(const ChainParams&, double fHz, double fs);

private:
    static constexpr int kBlock = 32;

    struct Ramp {  // coefficient set that moves linearly from cur to next over one block
        BiquadCoefs cur, next, delta;
        bool moving = false;
    };
    struct Band {
        BandType active = BandType::Off;  // type of the filter in `ramp` (Off = identity)
        Smoother lf, g, q;                // ln(freq), gain dB, Q
        Ramp ramp;
        bool live = false;  // smoothers or ramp still moving
        bool xf = false;    // crossfading from the old filter to the new one
        int xfPos = 0;
        bool oldIdentity = false;
        BiquadCoefs oldC;
        bool hasPending = false;
        BandParams pend{};
        std::vector<Biquad> st, stOld;  // per channel
        DesignCache cache;              // the per-block redesigns of a gain or Q glide reuse its grid
    };
    struct Rumble {
        Smoother lf;
        int mode = 24;  // slope of the chain that is (becoming) active
        int oldMode = 24;
        Ramp a, b1, b2;  // a: 12 dB/oct section; b1, b2: the two 24 dB/oct sections
        bool live = false, xf = false;
        int xfPos = 0;
        int pendSlope = -1;
        std::vector<Biquad> sa, sb1, sb2;  // per channel
        std::vector<double> rx1, rx2;      // per channel: last two inputs
    };

    void snapAll(const ChainParams&);
    void snapBand(Band&, const BandParams&);
    void snapRumble(float hz, int slope);
    void applyBand(int i, const BandParams&);
    void applyRumble(float hz, int slope);
    void startRumbleXf(int slope);
    void boundaryRumble();
    void boundaryBands();
    void runRumble(double* const* ch, int nCh, int pos, int len);
    void runCrossfade(Band&, double* const* ch, int nCh, int pos, int len);  // a band with xf set
    void runBands(double* const* ch, int nCh, int pos, int len);              // all 8 bands in order

    double fs_ = 48000.0;
    int maxCh_ = 0;
    int rumblePhase_ = 0;  // samples consumed in the current 32-sample block, rumble pass
    int bandPhase_ = 0;    // the same for the bands pass
    int xfLen_ = 480;
    bool primed_ = false;
    ChainParams p_{};
    Band bands_[8];
    Rumble rumble_;
};

}  // namespace om::dsp
