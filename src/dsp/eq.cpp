#include "dsp/eq.h"

#include "dsp/lanes.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace om::dsp {

namespace {

constexpr double kQ12 = 0.70710678118654752;     // 2nd-order Butterworth
constexpr double kQ24a = 0.54119610014619698;    // 4th-order Butterworth: 1 / (2 cos(pi/8))
constexpr double kQ24b = 1.30656296487637653;    //                        1 / (2 cos(3 pi/8))
constexpr double kSmoothMs = 20.0;
constexpr double kXfadeMs = 20.0;
constexpr double kMaxFreqRatio = 0.499;          // keep f0 below Nyquist for design()

bool bellOrShelf(BandType t) {
    return t == BandType::Bell || t == BandType::LowShelf || t == BandType::HighShelf;
}

// The single place that turns band settings into a filter: used by the audio path and by curveDb.
BiquadCoefs bandCoefs(BandType t, double f, double gainDb, double q, double fs, DesignCache* cache = nullptr) {
    if (t == BandType::Off) return BiquadCoefs{};
    f = std::min(f, kMaxFreqRatio * fs);
    if (!bellOrShelf(t)) gainDb = 0.0;
    return design(t, f, gainDb, q, fs, nullptr, cache);
}

BiquadCoefs rumbleCoefs(double f, double q, double fs) {
    return design(BandType::LowCut, std::min(f, kMaxFreqRatio * fs), 0.0, q, fs);
}

BiquadCoefs lerpStep(const BiquadCoefs& a, const BiquadCoefs& b, double s) {
    return {(b.b0 - a.b0) * s, (b.b1 - a.b1) * s, (b.b2 - a.b2) * s, (b.a1 - a.a1) * s, (b.a2 - a.a2) * s};
}

BiquadCoefs at(const BiquadCoefs& c, const BiquadCoefs& d, double m) {
    return {c.b0 + d.b0 * m, c.b1 + d.b1 * m, c.b2 + d.b2 * m, c.a1 + d.a1 * m, c.a2 + d.a2 * m};
}

inline double tick(Biquad& s, const BiquadCoefs& c, double x) {
    double y = c.b0 * x + c.b1 * s.x1 + c.b2 * s.x2 - c.a1 * s.y1 - c.a2 * s.y2;
    if (std::fabs(y) < 1e-30) y = 0.0;  // flush denormals out of the recursion
    s.x2 = s.x1;
    s.x1 = x;
    s.y2 = s.y1;
    s.y1 = y;
    return y;
}

inline double smoothstep(double t) { return t >= 1.0 ? 1.0 : t * t * (3.0 - 2.0 * t); }

template <class R>
void settle(R& r, const BiquadCoefs& c) {
    r.cur = r.next = c;
    r.delta = BiquadCoefs{0, 0, 0, 0, 0};
    r.moving = false;
}

template <class R>
void aim(R& r, const BiquadCoefs& n, int block) {
    r.cur = r.next;
    r.next = n;
    r.delta = lerpStep(r.cur, n, 1.0 / block);
    r.moving = true;
}

template <class R>
void land(R& r) {
    r.cur = r.next;
    r.delta = BiquadCoefs{0, 0, 0, 0, 0};
    r.moving = false;
}

template <class R>
BiquadCoefs coefAt(const R& r, int m) {
    return r.moving ? at(r.cur, r.delta, m) : r.cur;
}

void zero(std::vector<Biquad>& v) {
    for (Biquad& b : v) b = Biquad{};
}

// A cascade of N sections run sample-major: every section advances one sample before the next
// sample starts, for channels c (and c + 1 when V is Lane2). Each section computes exactly what
// tick() computes (same expression, same order, same denormal flush), so the result is
// bit-identical to running the sections one after the other over the block.
//
// Why sample-major: one sample's trip through the cascade is a long chain of dependent operations,
// but the recursions of different sections are independent, so the CPU overlaps consecutive
// samples. How many it overlaps depends on the instructions per sample, hence the second loop:
// inside a block the input history of section j is the output history of section j - 1, so after
// two samples each section only carries its own outputs. The first two samples use the stored
// input histories, which can differ (a band leaving a crossfade has fed the next band the mix,
// not its own filter's output).
template <int N, class V, class R>
void cascade(const R* const* ramps, Biquad* const* st, double* const* ch, int c, int pos, int len, int phase) {
    using O = lanes::Ops<V>;
    constexpr int W = O::kWidth;
    V x1[N], x2[N], y1[N], y2[N];
    V k0[N], k1[N], k2[N], k3[N], k4[N];  // coefficients of the sections that are not moving
    bool mv[N];
    for (int j = 0; j < N; ++j) {
        double a[W], b[W], d[W], e[W];
        for (int i = 0; i < W; ++i) {
            const Biquad& s = st[j][c + i];
            a[i] = s.x1;
            b[i] = s.x2;
            d[i] = s.y1;
            e[i] = s.y2;
        }
        x1[j] = O::make(a);
        x2[j] = O::make(b);
        y1[j] = O::make(d);
        y2[j] = O::make(e);
        mv[j] = ramps[j]->moving;
        const BiquadCoefs& k = ramps[j]->cur;
        k0[j] = O::splat(k.b0);
        k1[j] = O::splat(k.b1);
        k2[j] = O::splat(k.b2);
        k3[j] = O::splat(k.a1);
        k4[j] = O::splat(k.a2);
    }
    // One section, one sample: input v, input history p1, p2.
    auto section = [&](int j, int k, V v, V p1, V p2) {
        V b0 = k0[j], b1 = k1[j], b2 = k2[j], a1 = k3[j], a2 = k4[j];
        if (mv[j]) {
            const BiquadCoefs q = at(ramps[j]->cur, ramps[j]->delta, phase + k);
            b0 = O::splat(q.b0);
            b1 = O::splat(q.b1);
            b2 = O::splat(q.b2);
            a1 = O::splat(q.a1);
            a2 = O::splat(q.a2);
        }
        const V y = lanes::flushTiny(b0 * v + b1 * p1 + b2 * p2 - a1 * y1[j] - a2 * y2[j], 1e-30);
        y2[j] = y1[j];
        y1[j] = y;
        return y;
    };
    int k = 0;
    for (; k < len && k < 2; ++k) {
        V v = O::load(ch, c, pos + k);
        for (int j = 0; j < N; ++j) {
            const V y = section(j, k, v, x1[j], x2[j]);
            x2[j] = x1[j];
            x1[j] = v;
            v = y;
        }
        O::store(ch, c, pos + k, v);
    }
    if (k < len) {
        V in1 = x1[0], in2 = x2[0];  // section 0's input history; the others use y of the one before
        for (; k < len; ++k) {
            V v = O::load(ch, c, pos + k);
            V p1 = in1, p2 = in2;
            in2 = in1;
            in1 = v;
            for (int j = 0; j < N; ++j) {
                const V o1 = y1[j], o2 = y2[j];
                v = section(j, k, v, p1, p2);
                p1 = o1;
                p2 = o2;
            }
            O::store(ch, c, pos + k, v);
        }
        x1[0] = in1;
        x2[0] = in2;
        for (int j = 1; j < N; ++j) {
            x1[j] = y1[j - 1];
            x2[j] = y2[j - 1];
        }
    }
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i < W; ++i) {
            Biquad& s = st[j][c + i];
            s.x1 = O::get(x1[j], i);
            s.x2 = O::get(x2[j], i);
            s.y1 = O::get(y1[j], i);
            s.y2 = O::get(y2[j], i);
        }
    }
}

// Runs a cascade of N sections over every channel, two at a time.
template <int N, class R>
void cascadeN(const R* const* ramps, Biquad* const* st, double* const* ch, int nCh, int pos, int len, int phase) {
    int c = 0;
    for (; c + 1 < nCh; c += 2) cascade<N, lanes::Lane2>(ramps, st, ch, c, pos, len, phase);
    if (c < nCh) cascade<N, double>(ramps, st, ch, c, pos, len, phase);
}

// The section count as a compile-time constant, so the state arrays can live in registers.
// 1 <= nSec <= 8 (the 8 bands, or the rumble's 1 or 2 sections).
template <class R>
void cascadeAll(const R* const* ramps, Biquad* const* st, int nSec, double* const* ch, int nCh, int pos, int len,
                int phase) {
    switch (nSec) {
        case 1: cascadeN<1>(ramps, st, ch, nCh, pos, len, phase); break;
        case 2: cascadeN<2>(ramps, st, ch, nCh, pos, len, phase); break;
        case 3: cascadeN<3>(ramps, st, ch, nCh, pos, len, phase); break;
        case 4: cascadeN<4>(ramps, st, ch, nCh, pos, len, phase); break;
        case 5: cascadeN<5>(ramps, st, ch, nCh, pos, len, phase); break;
        case 6: cascadeN<6>(ramps, st, ch, nCh, pos, len, phase); break;
        case 7: cascadeN<7>(ramps, st, ch, nCh, pos, len, phase); break;
        case 8: cascadeN<8>(ramps, st, ch, nCh, pos, len, phase); break;
        default:
            // Unreachable: callers pass the 1 or 2 rumble sections, or 1..8 filtering bands (a run
            // with none skips the call). Any other count would leave the audio unfiltered without
            // a sound, so a debug build stops here.
            assert(nSec >= 1 && nSec <= 8);
            break;
    }
}

}  // namespace

void EqStage::prepare(double fs, int maxCh) {
    fs_ = fs > 0 ? fs : 48000.0;
    maxCh_ = std::max(0, maxCh);
    xfLen_ = std::max(1, static_cast<int>(std::lround(kXfadeMs * 0.001 * fs_)));
    primed_ = false;
    rumblePhase_ = bandPhase_ = 0;
    const size_t n = static_cast<size_t>(maxCh_);
    rumble_ = Rumble{};
    rumble_.lf.setTimeMs(kSmoothMs, fs_);
    rumble_.sa.assign(n, Biquad{});
    rumble_.sb1.assign(n, Biquad{});
    rumble_.sb2.assign(n, Biquad{});
    rumble_.rx1.assign(n, 0.0);
    rumble_.rx2.assign(n, 0.0);
    for (Band& b : bands_) {
        b = Band{};
        b.lf.setTimeMs(kSmoothMs, fs_);
        b.g.setTimeMs(kSmoothMs, fs_);
        b.q.setTimeMs(kSmoothMs, fs_);
        b.st.assign(n, Biquad{});
        b.stOld.assign(n, Biquad{});
    }
}

void EqStage::snapBand(Band& b, const BandParams& bp) {
    b.xf = false;
    b.hasPending = false;
    b.live = false;
    zero(b.st);
    zero(b.stOld);
    b.lf.reset(std::log(static_cast<double>(bp.freqHz)));
    b.q.reset(bp.q);
    if (bp.type == BandType::Off) {
        b.active = BandType::Off;
        b.g.reset(0.0);
        settle(b.ramp, BiquadCoefs{});
        return;
    }
    b.active = bp.type;
    b.g.reset(bellOrShelf(bp.type) ? bp.gainDb : 0.0);
    settle(b.ramp, bandCoefs(b.active, bp.freqHz, b.g.value(), bp.q, fs_));
}

void EqStage::snapRumble(float hz, int slope) {
    Rumble& r = rumble_;
    r.lf.reset(std::log(static_cast<double>(hz)));
    r.mode = r.oldMode = slope;
    r.xf = false;
    r.live = false;
    r.pendSlope = -1;
    const double f = static_cast<double>(hz);
    settle(r.a, rumbleCoefs(f, kQ12, fs_));
    settle(r.b1, rumbleCoefs(f, kQ24a, fs_));
    settle(r.b2, rumbleCoefs(f, kQ24b, fs_));
    zero(r.sa);
    zero(r.sb1);
    zero(r.sb2);
    std::fill(r.rx1.begin(), r.rx1.end(), 0.0);
    std::fill(r.rx2.begin(), r.rx2.end(), 0.0);
}

void EqStage::snapAll(const ChainParams& p) {
    snapRumble(p.rumbleHz, p.rumbleSlope);
    for (int i = 0; i < 8; ++i) snapBand(bands_[i], p.bands[i]);
    rumblePhase_ = bandPhase_ = 0;
}

void EqStage::reset() {
    if (primed_) snapAll(p_);
}

void EqStage::setParams(const ChainParams& in) {
    p_ = clamp(in);
    if (!primed_) {
        snapAll(p_);
        primed_ = true;
        return;
    }
    applyRumble(p_.rumbleHz, p_.rumbleSlope);
    for (int i = 0; i < 8; ++i) applyBand(i, p_.bands[i]);
}

void EqStage::applyRumble(float hz, int slope) {
    Rumble& r = rumble_;
    r.lf.setTarget(std::log(static_cast<double>(hz)));
    r.live = true;
    if (slope == r.mode) {
        r.pendSlope = -1;
    } else if (r.xf) {
        r.pendSlope = slope;
    } else {
        startRumbleXf(slope);
    }
}

void EqStage::startRumbleXf(int slope) {
    Rumble& r = rumble_;
    r.oldMode = r.mode;
    r.mode = slope;
    r.xf = true;
    r.xfPos = 0;
    r.pendSlope = -1;
    // The new chain starts in step with the smoother: highpass state is "input history, no output".
    const double f = std::exp(r.lf.value());
    if (slope == 12) {
        settle(r.a, rumbleCoefs(f, kQ12, fs_));
    } else {
        settle(r.b1, rumbleCoefs(f, kQ24a, fs_));
        settle(r.b2, rumbleCoefs(f, kQ24b, fs_));
    }
    // Prime the new chain with the input history and with the old chain's output history as its
    // own output history (right for pass-band content; a zero history would ring and leak into
    // the first milliseconds of the crossfade).
    for (size_t c = 0; c < r.sa.size(); ++c) {
        const Biquad& last = r.oldMode == 12 ? r.sa[c] : r.sb2[c];
        Biquad in;
        in.x1 = r.rx1[c];
        in.x2 = r.rx2[c];
        in.y1 = last.y1;
        in.y2 = last.y2;
        Biquad mid = in;  // second section: its input history is the first section's output
        mid.x1 = last.y1;
        mid.x2 = last.y2;
        if (slope == 12) {
            r.sa[c] = in;
        } else {
            r.sb1[c] = in;
            r.sb2[c] = mid;
        }
    }
}

void EqStage::applyBand(int i, const BandParams& bp) {
    Band& b = bands_[i];
    if (b.xf) {  // a crossfade is running: hold this until it ends
        b.pend = bp;
        b.hasPending = true;
        return;
    }
    const double lfT = std::log(static_cast<double>(bp.freqHz));
    const double gT = bellOrShelf(bp.type) ? static_cast<double>(bp.gainDb) : 0.0;
    const bool identityNow = b.active == BandType::Off ||
                             (bellOrShelf(b.active) && !b.live && b.g.value() == 0.0 && b.g.target() == 0.0);

    if (bp.type == BandType::Off) {
        if (b.active == BandType::Off) return;
        if (bellOrShelf(b.active)) {  // glide to 0 dB, skipped once it gets there
            b.g.setTarget(0.0);
            b.live = true;
            return;
        }
        // LowCut / HighCut -> Off: crossfade to the identity.
        b.oldC = coefAt(b.ramp, bandPhase_);
        b.oldIdentity = false;
        std::copy(b.st.begin(), b.st.end(), b.stOld.begin());
        b.active = BandType::Off;
        b.live = false;
        b.xf = true;
        b.xfPos = 0;
        return;
    }

    if (bp.type == b.active) {
        if (identityNow) {  // nothing audible is happening: jump freq/Q, glide only the gain
            b.lf.reset(lfT);
            b.q.reset(bp.q);
        } else {
            b.lf.setTarget(lfT);
            b.q.setTarget(bp.q);
        }
        b.g.setTarget(gT);
        b.live = true;
        return;
    }

    if (identityNow && bellOrShelf(bp.type)) {  // 0 dB -> 0 dB: switch type silently, glide gain in
        b.active = bp.type;
        b.lf.reset(lfT);
        b.q.reset(bp.q);
        b.g.reset(0.0);
        b.g.setTarget(gT);
        settle(b.ramp, bandCoefs(b.active, bp.freqHz, 0.0, bp.q, fs_));
        b.live = true;
        return;
    }

    // Crossfade: freeze the old filter, start the new one at its target settings.
    b.oldC = coefAt(b.ramp, bandPhase_);
    b.oldIdentity = identityNow;
    std::copy(b.st.begin(), b.st.end(), b.stOld.begin());  // old filter keeps its state; the new one inherits the history (continuity)
    b.active = bp.type;
    b.lf.reset(lfT);
    b.q.reset(bp.q);
    b.g.reset(gT);
    settle(b.ramp, bandCoefs(b.active, bp.freqHz, gT, bp.q, fs_));
    b.live = false;
    b.xf = true;
    b.xfPos = 0;
}

void EqStage::boundaryRumble() {
    Rumble& r = rumble_;
    if (r.live) {
        land(r.a);
        land(r.b1);
        land(r.b2);
        if (r.lf.settled()) {
            r.live = false;
        } else {
            const double f = std::exp(r.lf.step(kBlock));
            const bool need12 = r.mode == 12 || (r.xf && r.oldMode == 12);
            const bool need24 = r.mode == 24 || (r.xf && r.oldMode == 24);
            if (need12) aim(r.a, rumbleCoefs(f, kQ12, fs_), kBlock);
            if (need24) {
                aim(r.b1, rumbleCoefs(f, kQ24a, fs_), kBlock);
                aim(r.b2, rumbleCoefs(f, kQ24b, fs_), kBlock);
            }
        }
    }
}

void EqStage::boundaryBands() {
    for (Band& b : bands_) {
        if (!b.live) continue;
        b.ramp.cur = b.ramp.next;
        if (b.lf.settled() && b.g.settled() && b.q.settled()) {
            b.live = false;
            b.ramp.moving = false;
            b.ramp.delta = BiquadCoefs{0, 0, 0, 0, 0};
        } else {
            const double f = std::exp(b.lf.step(kBlock));
            const double g = b.g.step(kBlock);
            const double q = b.q.step(kBlock);
            aim(b.ramp, bandCoefs(b.active, f, g, q, fs_, &b.cache), kBlock);
        }
    }
}

void EqStage::runRumble(double* const* ch, int nCh, int pos, int len) {
    Rumble& r = rumble_;
    if (!r.xf) {  // the common case: one chain, sample-major across its sections
        for (int c = 0; c < nCh; ++c) {
            const double* x = ch[c] + pos;
            const size_t u = static_cast<size_t>(c);
            const double in1 = x[len - 1];
            const double in0 = len >= 2 ? x[len - 2] : r.rx1[u];
            r.rx2[u] = in0;
            r.rx1[u] = in1;
        }
        if (r.mode == 12) {
            const Ramp* ramps[1] = {&r.a};
            Biquad* st[1] = {r.sa.data()};
            cascadeAll(ramps, st, 1, ch, nCh, pos, len, rumblePhase_);
        } else {
            const Ramp* ramps[2] = {&r.b1, &r.b2};
            Biquad* st[2] = {r.sb1.data(), r.sb2.data()};
            cascadeAll(ramps, st, 2, ch, nCh, pos, len, rumblePhase_);
        }
        return;
    }
    // Slope crossfade: both chains run, the output fades from the old one to the new one.
    for (int c = 0; c < nCh; ++c) {
        double* x = ch[c] + pos;
        const double in1 = x[len - 1];
        const double in0 = len >= 2 ? x[len - 2] : r.rx1[static_cast<size_t>(c)];
        const size_t u = static_cast<size_t>(c);
        for (int k = 0; k < len; ++k) {
            const int m = rumblePhase_ + k;
            const double v = x[k];
            // chain output for a given slope
            auto chain = [&](int slope) {
                if (slope == 12) return tick(r.sa[u], coefAt(r.a, m), v);
                return tick(r.sb2[u], coefAt(r.b2, m), tick(r.sb1[u], coefAt(r.b1, m), v));
            };
            const double yn = chain(r.mode);
            const double yo = chain(r.oldMode);
            const double w = smoothstep(static_cast<double>(r.xfPos + k) / xfLen_);
            x[k] = yo + w * (yn - yo);
        }
        r.rx2[u] = in0;
        r.rx1[u] = in1;
    }
    r.xfPos += len;
    if (r.xfPos >= xfLen_) {
        r.xf = false;
        if (r.pendSlope >= 0 && r.pendSlope != r.mode) startRumbleXf(r.pendSlope);
        r.pendSlope = -1;
    }
}

void EqStage::runCrossfade(Band& b, double* const* ch, int nCh, int pos, int len) {
    for (int c = 0; c < nCh; ++c) {
        double* x = ch[c] + pos;
        Biquad& s = b.st[static_cast<size_t>(c)];
        Biquad& so = b.stOld[static_cast<size_t>(c)];
        const bool newIdentity = b.active == BandType::Off;
        for (int k = 0; k < len; ++k) {
            const double v = x[k];
            const double yo = b.oldIdentity ? v : tick(so, b.oldC, v);
            const double yn = newIdentity ? v : tick(s, coefAt(b.ramp, bandPhase_ + k), v);
            const double w = smoothstep(static_cast<double>(b.xfPos + k) / xfLen_);
            x[k] = yo + w * (yn - yo);
        }
    }
    b.xfPos += len;
    if (b.xfPos >= xfLen_) {
        b.xf = false;
        if (b.hasPending) {
            b.hasPending = false;
            applyBand(static_cast<int>(&b - bands_), b.pend);
        }
    }
}

void EqStage::runBands(double* const* ch, int nCh, int pos, int len) {
    // Bands in a crossfade keep their own loop (runCrossfade). Every other run of consecutive bands
    // goes through one sample-major cascade, bit-identical to ticking each band over the block in
    // turn. An identity band (Off, or a settled 0 dB bell or shelf) only keeps its history primed,
    // y = x, so a later start is seamless; its input is the output of the last filtering band
    // before it, or the run's input.
    int i = 0;
    while (i < 8) {
        if (bands_[i].xf) {
            runCrossfade(bands_[i], ch, nCh, pos, len);
            ++i;
            continue;
        }
        const Ramp* ramps[8];
        Biquad* st[8];
        int nAct = 0;
        Band* idle[8];
        int idleAfter[8];  // index into ramps/st of the filtering band before it, -1 for none
        int nIdle = 0;
        for (; i < 8 && !bands_[i].xf; ++i) {
            Band& b = bands_[i];
            const bool skip = b.active == BandType::Off ||
                              (bellOrShelf(b.active) && !b.live && b.g.value() == 0.0 && b.g.target() == 0.0);
            if (skip) {
                idle[nIdle] = &b;
                idleAfter[nIdle++] = nAct - 1;
            } else {
                ramps[nAct] = &b.ramp;
                st[nAct++] = b.st.data();
            }
        }
        // The run's input, for identity bands ahead of every filtering band.
        for (int k = 0; k < nIdle; ++k) {
            if (idleAfter[k] >= 0) continue;
            for (int c = 0; c < nCh; ++c) {
                const double* x = ch[c] + pos;
                Biquad& s = idle[k]->st[static_cast<size_t>(c)];
                const double nx2 = len >= 2 ? x[len - 2] : s.x1;
                s.x1 = s.y1 = x[len - 1];
                s.x2 = s.y2 = nx2;
            }
        }
        if (nAct > 0) cascadeAll(ramps, st, nAct, ch, nCh, pos, len, bandPhase_);
        // The rest see the output of a filtering band: its last two outputs after this block.
        for (int k = 0; k < nIdle; ++k) {
            if (idleAfter[k] < 0) continue;
            for (int c = 0; c < nCh; ++c) {
                const Biquad& p = st[idleAfter[k]][c];
                Biquad& s = idle[k]->st[static_cast<size_t>(c)];
                const double nx2 = len >= 2 ? p.y2 : s.x1;
                s.x1 = s.y1 = p.y1;
                s.x2 = s.y2 = nx2;
            }
        }
    }
}

void EqStage::process(double* const* ch, int nCh, int n) {
    if (!primed_ || n <= 0 || nCh <= 0) return;
    nCh = std::min(nCh, maxCh_);
    int pos = 0;
    while (pos < n) {
        if (rumblePhase_ == 0) boundaryRumble();
        if (bandPhase_ == 0) boundaryBands();
        const int len = std::min({n - pos, kBlock - rumblePhase_, kBlock - bandPhase_});
        runRumble(ch, nCh, pos, len);
        runBands(ch, nCh, pos, len);
        rumblePhase_ = (rumblePhase_ + len) % kBlock;
        bandPhase_ = (bandPhase_ + len) % kBlock;
        pos += len;
    }
}

void EqStage::processRumble(double* const* ch, int nCh, int n) {
    if (!primed_ || n <= 0 || nCh <= 0) return;
    nCh = std::min(nCh, maxCh_);
    int pos = 0;
    while (pos < n) {
        if (rumblePhase_ == 0) boundaryRumble();
        const int len = std::min(n - pos, kBlock - rumblePhase_);
        runRumble(ch, nCh, pos, len);
        rumblePhase_ = (rumblePhase_ + len) % kBlock;
        pos += len;
    }
}

void EqStage::processBands(double* const* ch, int nCh, int n) {
    if (!primed_ || n <= 0 || nCh <= 0) return;
    nCh = std::min(nCh, maxCh_);
    int pos = 0;
    while (pos < n) {
        if (bandPhase_ == 0) boundaryBands();
        const int len = std::min(n - pos, kBlock - bandPhase_);
        runBands(ch, nCh, pos, len);
        bandPhase_ = (bandPhase_ + len) % kBlock;
        pos += len;
    }
}

double EqStage::curveDb(const ChainParams& in, double fHz, double fs) {
    const ChainParams p = clamp(in);
    const double f0 = static_cast<double>(p.rumbleHz);
    double db;
    if (p.rumbleSlope == 12) {
        db = responseDb(rumbleCoefs(f0, kQ12, fs), fHz, fs);
    } else {
        db = responseDb(rumbleCoefs(f0, kQ24a, fs), fHz, fs) + responseDb(rumbleCoefs(f0, kQ24b, fs), fHz, fs);
    }
    for (const BandParams& b : p.bands) {
        if (b.type == BandType::Off) continue;
        db += responseDb(bandCoefs(b.type, b.freqHz, b.gainDb, b.q, fs), fHz, fs);
    }
    return db;
}

}  // namespace om::dsp
