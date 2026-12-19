#pragma once
// The full voice chain, as the APO runs it. Realtime rules: setParams(), setBypass(), process(),
// taps() and reset() never allocate, lock, throw or do I/O. prepare() allocates.
//
// Order (owner, 2026-12-12): rumble cut -> gate -> EQ bands -> de-esser -> compressor ->
// output gain -> limiter -> 0 dBFS safety clip. The limiter ceiling is the true last stage; the
// safety clip only exists to catch a bug and is counted when it engages.
//
// - process() takes interleaved float frames, deinterleaves them into per-channel doubles sized
//   in prepare(), and runs calls longer than maxFrames in maxFrames chunks.
// - Output gain glides through a 20 ms smoother in dB.
// - Bypass (setBypass(true) or params.enabled == false): equal-gain linear crossfade over 10 ms
//   between the processed path and a dry path delayed by latencyFrames(), so the two stay
//   sample-aligned. The processed path keeps running while bypassed, so switching back crossfades
//   into a chain whose detectors and filters are already settled on the live signal. The safety
//   clip sits on the processed path only: bypass passes the input through untouched (delayed).
// - Guards: every non-finite input sample becomes 0 before anything sees it. If a stage still
//   hands back a non-finite block, that stage is reset and the block silenced from there on.
//   Denormals: every stage flushes its own recursive state, so nothing depends on FTZ/DAZ.
// - Taps: levels over each process() call, stage gain reductions as each stage reports them
//   after the call (its last sample).
#include "dsp/compressor.h"
#include "dsp/deesser.h"
#include "dsp/eq.h"
#include "dsp/gate.h"
#include "dsp/limiter.h"
#include "dsp/meters.h"
#include "dsp/params.h"
#include "dsp/smoother.h"

#include <cstdint>
#include <vector>

namespace om::dsp {

namespace detail {

// True when every sample of the block is finite.
bool allFinite(const double* const* ch, int nCh, int n);

// Runs one stage over the block. A non-finite result (from a bug, or a state that blew up) resets
// the stage and silences the block, so one bad block never latches the rest of the stream.
// Returns false when it had to do that.
template <class Stage, class Run>
bool runGuarded(Stage& stage, Run&& run, double* const* ch, int nCh, int n) {
    run(stage, ch, nCh, n);
    if (allFinite(ch, nCh, n)) return true;
    stage.reset();
    for (int c = 0; c < nCh; ++c)
        for (int k = 0; k < n; ++k) ch[c][k] = 0.0;
    return false;
}

}  // namespace detail

class Chain {
public:
    // Non-RT, allocates. Returns false (and leaves the chain unprepared: process() then does
    // nothing) unless 8 kHz <= fs <= 384 kHz, 1 <= nCh <= 32 and 1 <= maxFrames <= 262144.
    // The last parameters given to setParams() (defaults before the first call) are re-applied, so
    // a format change resumes with the same settings.
    bool prepare(double fs, int nCh, int maxFrames);
    // RT-safe. Settings given before the first process() after prepare() or reset() take effect at
    // once; later ones glide (each stage's own smoothing, and the gain and bypass fades).
    void setParams(const ChainParams&);
    void setBypass(bool);  // RT-safe, 10 ms crossfade (instant before the first process(), as above)
    // RT. Interleaved, nCh channels as prepared; in and out may be the same buffer.
    void process(const float* in, float* out, int nFrames);
    const MeterTaps& taps() const { return taps_; }  // valid after each process()
    int latencyFrames() const { return lim_.latencyFrames(); }
    void reset();  // RT-safe: clears all audio state; gain and bypass jump to their targets
    // Samples the 0 dBFS safety clip has caught since prepare(). Expected to stay 0.
    uint64_t safetyClipCount() const { return clipCount_; }

private:
    void runBlock(const float* in, float* out, int n);
    bool wantWet() const { return !bypass_ && params_.enabled; }

    bool prepared_ = false;
    int nCh_ = 0;
    int maxFrames_ = 0;
    ChainParams params_{};
    bool bypass_ = false;
    bool fresh_ = false;  // no process() since prepare() or reset(): new settings land at once

    EqStage eq_;
    Gate gate_;
    DeEsser ess_;
    Compressor comp_;
    Limiter lim_;

    std::vector<double> wet_, dry_;  // nCh blocks of maxFrames, channel after channel
    std::vector<double*> wetCh_;     // channel pointers into wet_
    std::vector<double> delay_;      // dry delay line: nCh rings of latencyFrames()
    size_t delayPos_ = 0;

    Smoother gainDb_;
    double gainLin_ = 1.0;  // 10^(gainDb_/20), recomputed only while the gain moves
    int xfLen_ = 480;
    int xfPos_ = 0;  // 0 = all dry, xfLen_ = all processed

    MeterTaps taps_{};
    // Level sums of the process() call in progress.
    double inPeak_ = 0.0, outPeak_ = 0.0, inPow_ = 0.0, outPow_ = 0.0;
    uint64_t clipCount_ = 0;
};

}  // namespace om::dsp
