#pragma once
// Limiter: true-peak brickwall with lookahead. Realtime rules: setParams() and process() never
// allocate, lock, throw or do I/O. prepare() allocates (delay line, detector history, minimum deque
// and boxcar ring are sized there).
//
// Design values are fixed: lookahead L = floor(1.5 ms * fs) frames (66 / 72 / 144 at
// 44.1 / 48 / 96 kHz), plus the true-peak detector's group delay D = 42 frames, so the audio runs
// through an L + D frame delay (108 / 114 / 186 frames, 2.45 / 2.38 / 1.94 ms). The gain is
// computed on the undelayed signal and applied to the delayed one:
//   P[m] = peak of frame m including between the samples (detector below), channel-linked
//   r[m] = min(1, ceiling / P[m])                          required gain, known D frames after m
//   m[n] = min(r[n-L] .. r[n])                             sliding minimum over L+1 samples
//   h[n] = min(m[n], m[n] + a * (h[n-1] - m[n]))           instant down, 50 ms one-pole up
//   g[n] = (h[n-L+1] + .. + h[n]) / L                      boxcar attack over L samples
//   y[n] = min(g[n], ceiling / max over channels |x[n-L]|) * x[n-L]
// (indices of r, m, h and g run D frames behind the input). Every h in the boxcar of g[n] holds a
// minimum window that contains n-L, so g[n] <= r[n-L]: the lookahead gain alone holds the ceiling
// up to rounding. The output clamp (the min above, nudged so the product rounds <= ceiling) makes
// the sample peak |y[n]| <= ceiling exact in floating point, and also covers a ceiling lowered
// while frames gained for the old one are still in the delay: those are clamped hard for at most
// L + D frames (the true peak is held again once they are out). Below the ceiling every gain is
// exactly 1.0, so the output is a bit-exact delayed copy. "Below" means below the detector's
// estimate: it reads a hair high near a crest (the parabola and its cap), so material whose true
// peak sits within about 0.01 dB under the ceiling can already get a gain a hair under 1.
//
// True-peak detector (Ruling 54b): 4x oversampled, on the limiter's input only; the audio path is
// the plain delay above. Two half-band stages in float: an 80-tap Kaiser-windowed sinc (beta 7)
// gives the point halfway between two frames, then an 8-tap one (beta 5) on that 2x sequence gives
// the quarter points, each normalised to unity DC gain. Cascade response at 48 kHz: within
// -0.004 / +0.009 dB to 20 kHz, images down >= 56.4 dB from 28 kHz (44.1 kHz: the same to 20 kHz,
// >= 56.4 dB from 24.1 kHz). A parabola through each local maximum of |.| on the 4x grid and its
// two neighbours then refines the crest between grid points (capped at 1/cos(pi/8), the most a tone
// below Nyquist rises between two 4x points): the grid alone can miss up to 0.69 dB near Nyquist.
// P[m] is the largest of |x[m]| and the refined points of the intervals on both sides of m, so the
// gains of both frames around an inter-sample peak hold it.
// Accuracy, against a 16x reference far sharper than the detector (512-tap Kaiser sinc, beta 12,
// in tests/dsp/test_limiter.cpp): the output true peak stays within +0.03 dB of the ceiling for
// noise band-limited to 0.9 * fs/2 and for tones; full-band white noise reaches up to +0.68 dB
// (tests allow 1 dB), because its top 10 % below Nyquist is where the detector's roll-off cannot
// follow (still under 0 dBFS at the default -1 dBFS ceiling; real converters filter that band out).
// Exact skips: when no sample of the 84 frames the detector reads for a frame exceeds
// ceiling / (bound of the cascade, the refinement and the float rounding), no detected point can
// exceed the ceiling, so nothing is interpolated (and no detector history is kept) until a louder
// sample arrives; the refinement runs only where the cap could lift a point over the ceiling. Both
// give the same r as computing everything (test: skipping_detection_is_bit_identical_to_detecting_
// every_frame, including the input that reaches the bound). The bound is the sum of |tap|, about
// 3.26 with the cap, so the detector sleeps while the input stays 10.3 dB under the ceiling. A
// tighter split (near taps x a short window's max, tails x the long window's max) gains nothing:
// the sinc tails alone sum to 0.5 .. 1.7, so near a loud passage the split bound is no lower.
//
// latencyFrames() is fixed by prepare(); before the first setParams the audio is still delayed by
// it, with gain 1. Channels beyond maxCh are left untouched (they have no delay line).
#include "dsp/params.h"

#include <cstdint>
#include <vector>

namespace om::dsp {

class Limiter {
public:
    void prepare(double fs, int maxCh);  // non-RT: sizes the delay line and the gain rings
    void setParams(const ChainParams&);  // RT-safe
    void process(double* const* ch, int nCh, int n);  // RT
    float grDb() const;                               // gain applied to the last frame, <= 0 dB
    int latencyFrames() const { return lookahead_ + kDetDelay; }
    void reset();  // clears the delay line, the detector and the gain state (gain 1, GR 0 dB)

    // Group delay of the true-peak detector in frames. The gain of frame m needs the quarter points
    // up to x[m + 1]; the second stage reads the 2x grid up to the half point after x[m + 2], and
    // that half point's first stage reads the input up to x[m + 2 + 40]. So m is decided once
    // x[m + 42] has arrived: 40 frames for the first stage, 2 for the second.
    static constexpr int kDetDelay = 42;

private:
    friend struct LimiterTestAccess;  // tests compare the skipping detector with detectAlways_

    static constexpr int kHalf1 = 40;  // first stage: taps on each side of the half point (frames)
    static constexpr int kHalf2 = 4;   // second stage: taps on each side (points of the 2x grid)
    static constexpr int kWin = 2 * kHalf1 + kHalf2;  // input frames one detected frame depends on
    static constexpr int kMids = 8;    // ring of half points per channel (5 in use), power of two

    double fs_ = 48000.0;
    int maxCh_ = 0;
    int lookahead_ = 0;  // L

    double ceil_ = 0.0;  // linear; +inf until the first setParams, so nothing is limited
    double release_ = 0.0;

    // Detector taps, folded (both stages are symmetric): tap k weights w[k] + w[2 * half - 1 - k].
    float tap1_[kHalf1] = {};
    float tap2_[kHalf2] = {};
    double skipBound_ = 0.0;  // see prepare()
    double skipAt_ = 0.0;     // ceil_ / skipBound_: a window with no sample above it is skipped

    std::vector<float> hist_;  // maxCh_ rings of the last kWin input frames, each stored twice
    std::vector<float> mids_;  // maxCh_ rings of kMids half points
    std::vector<double> peaks_;  // channel-linked |x| of the last kDetDelay + 1 frames
    size_t histPos_ = 0, midPos_ = 0, peakPos_ = 0;
    int hot_ = 0;            // frames until the detector window holds no sample above skipAt_
    bool live_ = false;      // hist_ holds the last kWin frames (it is only written while hot)
    bool keepHist_ = false;  // the delay line is too short to refill hist_ from: always write it
    bool rearm_ = false;     // the ceiling changed: detect over the whole window again
    double prevPeak_ = 0.0;  // refined peak of the interval before the frame in decision

    std::vector<double> delay_;  // maxCh_ rings of L + D frames, channel after channel
    size_t delayPos_ = 0;
    std::vector<double> box_;    // the last L values of h
    size_t pos_ = 0;             // write position of box_
    double sum_ = 0.0;           // running sum of box_
    double lap_ = 0.0;           // sum of the values written since pos_ last wrapped

    // Monotonic deque of (frame, r) over the last L+1 frames, in a fixed ring of L+1 slots.
    std::vector<uint64_t> dqFrame_;
    std::vector<double> dqVal_;
    size_t dqHead_ = 0, dqSize_ = 0;
    uint64_t frame_ = 0;

    bool detectAlways_ = false;  // test only: detect every frame and refine every crest (no skips)

    double h_ = 1.0;  // released hold-minimum
    double g_ = 1.0;  // gain applied to the last frame
};

}  // namespace om::dsp
