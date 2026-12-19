#pragma once
// De-esser: split-band compressor on the sibilance band. Realtime rules: setParams() and process()
// never allocate, lock, throw or do I/O. prepare() allocates (per-channel state is sized there).
//
// Design values are fixed: Linkwitz-Riley 4th-order crossover at essFreqHz (low = LP*LP,
// high = HP*HP, Butterworth sections). The sections are TPT state-variable filters, the bilinear
// transform of the analog prototype, so low + high is an exact digital allpass up to Nyquist (the
// matched designs of biquad.h do not keep the bands complementary up there). TPT stays clean under
// per-sample coefficient changes, so essFreqHz glides through a 20 ms log-domain smoother with the
// coefficient recomputed every sample. essThreshDb glides the same way (20 ms, dB domain).
// Detector: channel-linked peak of the high band (max |high| over channels), one-pole follower,
// attack 0.5 ms, release 60 ms. Above essThreshDb the high band is reduced 4:1, at most 12 dB;
// out = low + g * high.
//
// With no reduction the output is low + high: an allpass of the input, not a bit-exact copy.
#include "dsp/params.h"
#include "dsp/smoother.h"

#include <vector>

namespace om::dsp {

class DeEsser {
public:
    void prepare(double fs, int maxCh);  // non-RT: sizes per-channel state for maxCh
    void setParams(const ChainParams&);  // RT-safe
    // RT. Before the first setParams: passthrough. Channels beyond maxCh are left untouched.
    void process(double* const* ch, int nCh, int n);
    float grDb() const { return static_cast<float>(gr_); }  // current gain reduction, <= 0 dB
    void reset();  // clears filter, detector and gain state; the split jumps to its target

private:
    struct Svf {  // TPT state-variable filter: the two integrator states
        double ic1 = 0.0, ic2 = 0.0;
    };
    struct Channel {
        Svf split;  // one SVF gives both the first LP and the first HP
        Svf low, high;
    };

    void setCoefs(double fHz);
    void setThreshLin();  // threshLin_ and floorLin_ from thresh_.value()
    template <class V>
    void crossover(double* const* ch, int c, int pos, int len, bool gliding);  // channels c (and c + 1)

    static constexpr int kChunk = 64;  // process() works in chunks of this many samples

    double fs_ = 48000.0;
    int maxCh_ = 0;
    bool primed_ = false;

    Smoother lf_;  // ln(split frequency)
    double a1_ = 0.0, a2_ = 0.0, a3_ = 0.0;  // TPT SVF coefficients, shared by every section
    Smoother thresh_;          // essThreshDb, dB
    double threshLin_ = 0.0;   // 10^(thresh_/20), recomputed only while thresh_ moves
    double floorLin_ = 0.0;    // envelope above which GR is exactly the floor (see setThreshLin)
    double floorGain_ = 1.0;   // linear gain of the GR floor

    std::vector<Channel> st_;
    std::vector<double> lowS_, highS_;  // band samples of the current chunk, kChunk per channel
    double ca1_[kChunk]{}, ca2_[kChunk]{}, ca3_[kChunk]{};  // per-sample coefficients while the split glides

    double attack_ = 0.0, release_ = 0.0;  // one-pole coefficients
    double env_ = 0.0;                     // linked peak level of the high band (linear)
    double gr_ = 0.0;                      // gain reduction, dB
};

}  // namespace om::dsp
