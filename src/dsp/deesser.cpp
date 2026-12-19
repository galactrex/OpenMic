#include "dsp/deesser.h"

#include "dsp/lanes.h"

#include <algorithm>
#include <cmath>

namespace om::dsp {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kK = 1.4142135623730951;  // 1/Q of a Butterworth section, Q = 0.7071
constexpr double kSmoothMs = 20.0;
constexpr double kAttackMs = 0.5;
constexpr double kReleaseMs = 60.0;
constexpr double kSlope = 1.0 - 1.0 / 4.0;  // 4:1 above the threshold
constexpr double kMaxGrDb = -12.0;
constexpr double kMaxFreqRatio = 0.499;  // keeps tan() finite when fs is low
constexpr double kTiny = 1e-30;          // states below this are flushed (no denormal tails)
constexpr double kDbToNeper = 0.11512925464970229;  // ln(10) / 20

double onePole(double ms, double fs) { return std::exp(-1.0 / (ms * 0.001 * fs)); }

double flush(double v) { return std::fabs(v) < kTiny ? 0.0 : v; }

template <class V>
struct Taps {
    V lp, hp;
};

// One TPT SVF step (Zavalishin); hp = x - k*bp - lp, with the same sign as lp, so LP*LP + HP*HP
// sums in phase to the allpass (s^2 - k s + 1) / (s^2 + k s + 1). V is double or a Lane2 of two
// channels; a lane computes exactly what the double version computes (see lanes.h).
template <class V>
inline Taps<V> svf(V& ic1, V& ic2, V a1, V a2, V a3, V x) {
    using O = lanes::Ops<V>;
    const V v3 = x - ic2;
    const V v1 = a1 * ic1 + a2 * v3;
    const V v2 = ic2 + a2 * ic1 + a3 * v3;
    ic1 = lanes::flushTiny(O::splat(2.0) * v1 - ic1, kTiny);
    ic2 = lanes::flushTiny(O::splat(2.0) * v2 - ic2, kTiny);
    return {v2, x - O::splat(kK) * v1 - v2};
}

}  // namespace

void DeEsser::prepare(double fs, int maxCh) {
    fs_ = fs > 0 ? fs : 48000.0;
    maxCh_ = std::max(0, maxCh);
    const size_t n = static_cast<size_t>(maxCh_);
    st_.assign(n, Channel{});
    lowS_.assign(n * kChunk, 0.0);
    highS_.assign(n * kChunk, 0.0);
    lf_.setTimeMs(kSmoothMs, fs_);
    thresh_.setTimeMs(kSmoothMs, fs_);
    attack_ = onePole(kAttackMs, fs_);
    release_ = onePole(kReleaseMs, fs_);
    // What process() computes for GR on the floor, and it must be that call's bits exactly. With a
    // constant argument a compiler may fold exp at compile time (GCC and Clang do, correctly
    // rounded), which can differ in the last bit from the runtime exp that process() calls. The
    // volatile read keeps this a runtime call into the same library. Verified bit-identical with
    // MSVC x64 (tests/dsp/test_chain_golden.cpp); elsewhere it rests on this runtime call.
    volatile double floorDb = kMaxGrDb;
    floorGain_ = std::exp(floorDb * kDbToNeper);
    primed_ = false;
    reset();
}

void DeEsser::reset() {
    std::fill(st_.begin(), st_.end(), Channel{});
    env_ = 0.0;
    gr_ = 0.0;
    lf_.reset(lf_.target());
    thresh_.reset(thresh_.target());
    setThreshLin();
    if (primed_) setCoefs(std::exp(lf_.value()));
}

void DeEsser::setParams(const ChainParams& in) {
    const ChainParams p = clamp(in);
    const double lf = std::log(static_cast<double>(p.essFreqHz));
    if (!primed_) {
        lf_.reset(lf);
        thresh_.reset(p.essThreshDb);
        // The same expressions as reset(), so a reset reproduces this state bit for bit.
        setCoefs(std::exp(lf_.value()));
        setThreshLin();
        primed_ = true;
    } else {
        lf_.setTarget(lf);
        thresh_.setTarget(p.essThreshDb);
    }
}

void DeEsser::setCoefs(double fHz) {
    const double g = std::tan(kPi * std::min(fHz, kMaxFreqRatio * fs_) / fs_);
    a1_ = 1.0 / (1.0 + g * (g + kK));
    a2_ = g * a1_;
    a3_ = g * a2_;
}

void DeEsser::setThreshLin() {
    threshLin_ = std::pow(10.0, thresh_.value() / 20.0);
    // The level above which the reduction sits on its floor: -(L - T) * kSlope <= kMaxGrDb for
    // L >= T - kMaxGrDb / kSlope. The guard factor puts it 8.7e-6 dB higher, far beyond the
    // rounding of log10 and pow (about 1e-13 dB here), so above it the full expression would also
    // give exactly kMaxGrDb: skipping it changes no bit.
    floorLin_ = std::pow(10.0, (thresh_.value() - kMaxGrDb / kSlope) / 20.0) * (1.0 + 1e-6);
}

// The crossover of channels c (and c + 1 when V is Lane2) over one chunk, into lowS_ / highS_.
// The filter states stay in registers for the whole chunk instead of going through memory every
// sample. While the split glides, the coefficients of each sample come from ca1_..ca3_.
template <class V>
void DeEsser::crossover(double* const* ch, int c, int pos, int len, bool gliding) {
    using O = lanes::Ops<V>;
    constexpr int W = O::kWidth;
    double s[6][W];
    double* lo[W];
    double* hi[W];
    for (int i = 0; i < W; ++i) {
        const Channel& st = st_[static_cast<size_t>(c + i)];
        s[0][i] = st.split.ic1;
        s[1][i] = st.split.ic2;
        s[2][i] = st.low.ic1;
        s[3][i] = st.low.ic2;
        s[4][i] = st.high.ic1;
        s[5][i] = st.high.ic2;
        lo[i] = lowS_.data() + static_cast<size_t>(c + i) * kChunk;
        hi[i] = highS_.data() + static_cast<size_t>(c + i) * kChunk;
    }
    V i0 = O::make(s[0]), i1 = O::make(s[1]), i2 = O::make(s[2]), i3 = O::make(s[3]), i4 = O::make(s[4]),
      i5 = O::make(s[5]);
    V a1 = O::splat(a1_), a2 = O::splat(a2_), a3 = O::splat(a3_);
    for (int k = 0; k < len; ++k) {
        if (gliding) {
            a1 = O::splat(ca1_[k]);
            a2 = O::splat(ca2_[k]);
            a3 = O::splat(ca3_[k]);
        }
        const Taps<V> t = svf(i0, i1, a1, a2, a3, O::load(ch, c, pos + k));
        const V l = svf(i2, i3, a1, a2, a3, t.lp).lp;
        const V h = svf(i4, i5, a1, a2, a3, t.hp).hp;
        for (int i = 0; i < W; ++i) {
            lo[i][k] = O::get(l, i);
            hi[i][k] = O::get(h, i);
        }
    }
    for (int i = 0; i < W; ++i) {
        Channel& st = st_[static_cast<size_t>(c + i)];
        st.split.ic1 = O::get(i0, i);
        st.split.ic2 = O::get(i1, i);
        st.low.ic1 = O::get(i2, i);
        st.low.ic2 = O::get(i3, i);
        st.high.ic1 = O::get(i4, i);
        st.high.ic2 = O::get(i5, i);
    }
}

void DeEsser::process(double* const* ch, int nCh, int n) {
    if (!primed_ || n <= 0 || nCh <= 0) return;
    nCh = std::min(nCh, maxCh_);
    // Chunked so the crossover can run channel by channel with its state in registers. The split
    // and threshold smoothers do not depend on the audio, so advancing the split for a whole
    // chunk ahead of the detector loop gives every sample the same values as before.
    for (int pos = 0; pos < n; pos += kChunk) {
        const int len = std::min(kChunk, n - pos);
        const bool gliding = !lf_.settled();
        if (gliding) {
            for (int k = 0; k < len; ++k) {
                if (!lf_.settled()) setCoefs(std::exp(lf_.next()));
                ca1_[k] = a1_;
                ca2_[k] = a2_;
                ca3_[k] = a3_;
            }
        }
        int c = 0;
        for (; c + 1 < nCh; c += 2) crossover<lanes::Lane2>(ch, c, pos, len, gliding);
        if (c < nCh) crossover<double>(ch, c, pos, len, gliding);

        double env = env_, gr = gr_;
        for (int k = 0; k < len; ++k) {
            // GR follows the threshold with no smoothing after the detector, so a threshold step
            // would step the high-band gain by 0.75 of it in one sample.
            if (!thresh_.settled()) {
                thresh_.next();
                setThreshLin();
            }
            double peak = 0.0;  // in channel order, as std::max over the channels one by one
            for (c = 0; c < nCh; ++c) peak = std::max(peak, std::fabs(highS_[static_cast<size_t>(c) * kChunk + k]));

            env = peak + (env - peak) * (peak > env ? attack_ : release_);
            env = flush(env);
            // Below the threshold the log is skipped: the common case costs no transcendental. Far
            // enough above it (floorLin_) the reduction is exactly the floor, and its gain a constant.
            double g = 1.0;
            if (env > floorLin_) {
                gr = kMaxGrDb;
                g = floorGain_;
            } else {
                gr = env > threshLin_ ? std::max(kMaxGrDb, -(20.0 * std::log10(env) - thresh_.value()) * kSlope) : 0.0;
                if (gr != 0.0) g = std::exp(gr * kDbToNeper);
            }
            for (c = 0; c < nCh; ++c) {
                const size_t u = static_cast<size_t>(c) * kChunk + static_cast<size_t>(k);
                ch[c][pos + k] = lowS_[u] + g * highS_[u];
            }
        }
        env_ = env;
        gr_ = gr;
    }
}

}  // namespace om::dsp
