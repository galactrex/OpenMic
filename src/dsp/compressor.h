#pragma once
// Compressor / leveler. Realtime rules: setParams() and process() never allocate, lock, throw or
// do I/O; prepare() does not allocate either (all state is linked and fixed-size).
//
// Topology (Giannoulis, Massberg & Reiss 2012, log-domain feed-forward): linked level
// x_dB = 20*log10(max over channels |x|) -> static gain computer (compThreshDb, compRatio, 6 dB
// quadratic soft knee) -> smooth DECOUPLED peak detector on the gain reduction: a release stage
// y1 = max(L, aR*y1 + (1-aR)*L) followed by a one-pole attack stage. Decoupled rather than
// branching because the level is the instantaneous |x|: on a sine the computed GR only peaks near
// the waveform peaks, and a branching smoother (attack only while above its state) settles up to
// 0.9 dB short of the static curve. The release stage holds each peak, so tonal input lands on the
// curve.
//
// Program-dependent release: a slow path runs the same detector on the same computed GR with a
// release of 12 x compReleaseMs, but it only charges while the fast path has been continuously
// deeper than -1 dB for more than 300 ms; otherwise its input is 0 dB and it lets go at the slow
// rate. Applied GR = the larger reduction of the two. 12x because the slow path must not follow a
// 4 Hz syllable envelope: at 5x a +-6 dB modulation still pumped the gain by ~2.2 dB, at 12x by
// ~1.2 dB. Short peaks recover at the fast release; after a sustained loud passage the gain takes
// 1.4 s and more to come back, which is the intended leveler behaviour.
//
// Linked state only (one detector, one gain for every channel), so process() handles any channel
// count; maxCh only exists to keep the stage interface uniform. compRatio 1 is an exact identity.
#include "dsp/params.h"

namespace om::dsp {

class Compressor {
public:
    void prepare(double fs, int maxCh);  // non-RT
    void setParams(const ChainParams&);  // RT-safe; time constants and curve change at once
    void process(double* const* ch, int nCh, int n);  // RT. Before the first setParams: passthrough.
    float grDb() const { return static_cast<float>(gr_); }  // applied gain reduction, <= 0 dB
    void reset();  // clears both detectors and the sustain counter (GR 0 dB)

private:
    double fs_ = 48000.0;
    bool primed_ = false;

    double threshDb_ = -22.0;
    double slope_ = 0.0;      // 1/ratio - 1, <= 0
    double kneeLoLin_ = 0.0;  // linear level of the knee's lower edge: below it no log is taken
    double attack_ = 0.0, release_ = 0.0, slowRelease_ = 0.0;  // one-pole coefficients
    int sustainLen_ = 0;                                      // 300 ms in samples

    // Detector states hold the reduction as a positive dB amount.
    double fastHold_ = 0.0, fast_ = 0.0;  // release stage, attack stage
    double slowHold_ = 0.0, slow_ = 0.0;
    int sustain_ = 0;  // samples the fast path has been deeper than -1 dB, saturates past the limit
    double gr_ = 0.0;  // applied GR, dB (<= 0)

    static constexpr int kChunk = 64;  // process() works in chunks of this many samples
    double want_[kChunk]{};            // per sample of the chunk: wanted reduction, dB
    double grs_[kChunk]{};             //                          applied GR, dB
};

}  // namespace om::dsp
