#include "dsp/limiter.h"

#include "dsp/lanes.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace om::dsp {

namespace {

constexpr double kReleaseMs = 50.0;
// Once the released gain is this close to its target it lands on it, so after limiting the gain
// returns to exactly 1.0 (bit-exact output) in about 1 s instead of creeping for about 2 s. The
// jump only ever raises h to m, which keeps h <= m, the one property the ceiling relies on.
constexpr double kSnap = 1e-9;

constexpr double kPi = 3.14159265358979323846;
constexpr double kBeta1 = 7.0, kBeta2 = 5.0;  // Kaiser window of each detector stage
// 1 / cos(pi / 8): the most a tone below Nyquist rises between two points of a 4x grid. Caps the
// parabolic refinement, which a triple that is no tone's crest could otherwise push higher.
constexpr double kRefineCap = 1.0823922002923939;
// Relative slack of the skip bound over the detector's float rounding (a few 1e-6 at most: float
// input, sums of at most 40 terms).
constexpr double kSkipSlack = 1e-4;

// Modified Bessel function of the first kind, order 0 (power series; converges fast for x <= 10).
double besselI0(double x) {
    double sum = 1.0, term = 1.0;
    for (int k = 1; k < 100; ++k) {
        const double f = x / (2.0 * k);
        term *= f * f;
        sum += term;
        if (term < 1e-17 * sum) break;
    }
    return sum;
}

// Half-band interpolation taps: tap k of 2 * half weights the sample half - 1/2 - k steps before the
// point, Kaiser-windowed sinc scaled to unity DC gain. Symmetric, so only the first half is kept.
template <int Half>
void halfBand(double beta, float (&out)[Half]) {
    double t[Half], sum = 0.0;
    for (int k = 0; k < Half; ++k) {
        const double x = 0.5 + Half - 1 - k, u = x / Half;
        t[k] = std::sin(kPi * x) / (kPi * x) * besselI0(beta * std::sqrt(1.0 - u * u)) / besselI0(beta);
        sum += 2.0 * t[k];
    }
    for (int k = 0; k < Half; ++k) out[k] = static_cast<float>(t[k] / sum);
}

#if OM_DSP_SSE2
// p[3], p[2], p[1], p[0] in lanes 0 .. 3.
inline __m128 loadReversed(const float* p) {
    const __m128 v = _mm_loadu_ps(p);
    return _mm_shuffle_ps(v, v, _MM_SHUFFLE(0, 1, 2, 3));
}
#endif

// The point halfway through an 80-frame window w (oldest first), folded around its centre:
// sum over k < 40 of tap[k] * (w[k] + w[79 - k]). `last` is w[79], passed in a register: it was
// usually stored a moment ago, and a vector load spanning that fresh scalar store stalls (store
// forwarding fails), which cost about 15% of the detector. Two accumulators shorten the add chain;
// the scalar fallback adds in the same order as the SSE lanes.
float halfPoint(const float* w, float last, const float* tap) {
    constexpr int H = 40, N = 2 * H;
    static_assert(H % 8 == 0, "the loop takes 8 taps per step");
#if OM_DSP_SSE2
    __m128 a0 = _mm_setzero_ps(), a1 = a0;
    for (int k = 0; k < H; k += 8) {
        // w[N-1-k], w[N-2-k], ... reversed to line up with w[k], w[k+1], ...
        const __m128 hiA = k == 0 ? _mm_set_ps(w[N - 4], w[N - 3], w[N - 2], last)
                                  : loadReversed(w + N - 4 - k);
        const __m128 hiB = loadReversed(w + N - 8 - k);
        const __m128 s0 = _mm_add_ps(_mm_loadu_ps(w + k), hiA);
        const __m128 s1 = _mm_add_ps(_mm_loadu_ps(w + k + 4), hiB);
        a0 = _mm_add_ps(a0, _mm_mul_ps(_mm_loadu_ps(tap + k), s0));
        a1 = _mm_add_ps(a1, _mm_mul_ps(_mm_loadu_ps(tap + k + 4), s1));
    }
    const __m128 a = _mm_add_ps(a0, a1);
    const __m128 b = _mm_add_ps(a, _mm_movehl_ps(a, a));          // lanes 0+2, 1+3
    return _mm_cvtss_f32(_mm_add_ss(b, _mm_shuffle_ps(b, b, 1)));  // (0+2) + (1+3)
#else
    float acc[8] = {};  // [accumulator * 4 + lane]
    for (int k = 0; k < H; k += 8)
        for (int j = 0; j < 8; ++j) acc[j] += tap[k + j] * (w[k + j] + (k + j == 0 ? last : w[N - 1 - k - j]));
    float a[4];
    for (int j = 0; j < 4; ++j) a[j] = acc[j] + acc[4 + j];
    return (a[0] + a[2]) + (a[1] + a[3]);
#endif
}

// The point halfway between z[3] and z[4] of 8 consecutive points of the 2x grid.
float quarterPoint(const float* z, const float* tap) {
    return tap[0] * (z[0] + z[7]) + tap[1] * (z[1] + z[6]) + tap[2] * (z[2] + z[5]) + tap[3] * (z[3] + z[4]);
}

// Peak of the parabola through (-1, a), (0, b), (1, c), for b the largest in magnitude (a signed
// extremum, so the vertex is within half a step of it and at least |b|), capped at kRefineCap * |b|.
double crest(double a, double b, double c) {
    const double mb = std::fabs(b);
    const double den = a - 2.0 * b + c;
    if (den == 0.0) return mb;
    const double d = a - c;
    return std::min(std::fabs(b - d * d / (8.0 * den)), kRefineCap * mb);
}

}  // namespace

void Limiter::prepare(double fs, int maxCh) {
    fs_ = fs > 0 ? fs : 48000.0;
    maxCh_ = std::max(0, maxCh);
    // 1.5 ms as fs * 3 / 2000: exact for integer rates, where fs * 0.0015 can land a hair under
    // the integer (0.0015 has no exact binary form) and floor would lose a frame. At least one
    // frame so the boxcar is defined at absurdly low rates.
    lookahead_ = std::max(1, static_cast<int>(std::floor(fs_ * 3.0 / 2000.0)));
    const size_t L = static_cast<size_t>(lookahead_);
    const size_t nCh = static_cast<size_t>(maxCh_);
    delay_.assign(nCh * (L + kDetDelay), 0.0);
    hist_.assign(nCh * 2 * kWin, 0.0f);
    mids_.assign(nCh * kMids, 0.0f);
    peaks_.assign(kDetDelay + 1, 0.0);
    keepHist_ = L + kDetDelay < static_cast<size_t>(kWin);  // below about 27 kHz
    box_.assign(L, 1.0);
    dqFrame_.assign(L + 1, 0);
    dqVal_.assign(L + 1, 1.0);
    release_ = std::exp(-1.0 / (kReleaseMs * 0.001 * fs_));

    halfBand(kBeta1, tap1_);
    halfBand(kBeta2, tap2_);
    // Skip bound: with every input sample of a window at most M in magnitude, a half point is at
    // most s1 * M and a quarter point at most c * M, where s1 and c are the sums of |tap| of the
    // first stage and of the whole cascade (the quarter point as one filter on the input). The
    // refinement adds at most kRefineCap, the float rounding less than kSkipSlack.
    double s1 = 0.0;
    for (const float t : tap1_) s1 += 2.0 * std::fabs(static_cast<double>(t));
    // The cascade for the point between z[3] = a half point and z[4] = an input sample (the other
    // quarter phase is its mirror image). Input offsets run from -kHalf1 - 1 to kHalf1 + 2 around
    // the input sample z[4]; z[2i] are input samples, z[2i+1] half points.
    double c[2 * kHalf1 + 4] = {};
    auto at = [&](int offset) -> double& { return c[offset + kHalf1 + 1]; };
    for (int k = 0; k < 2 * kHalf2; ++k) {
        const double g = tap2_[std::min(k, 2 * kHalf2 - 1 - k)];
        const int zi = k - 4;  // grid index relative to the input sample z[4]: -4 .. 3
        if ((zi & 1) == 0) {
            at(zi / 2) += g;
        } else {
            // the half point after input offset j = (zi - 1) / 2 reads offsets j - kHalf1 + 1 .. j + kHalf1
            const int j = (zi - 1) / 2;
            for (int t = 0; t < 2 * kHalf1; ++t)
                at(j - kHalf1 + 1 + t) += g * tap1_[std::min(t, 2 * kHalf1 - 1 - t)];
        }
    }
    double cq = 0.0;
    for (const double v : c) cq += std::fabs(v);
    skipBound_ = std::max({s1, cq, 1.0}) * kRefineCap * (1.0 + kSkipSlack);

    ceil_ = std::numeric_limits<double>::infinity();
    skipAt_ = ceil_;
    reset();
}

void Limiter::reset() {
    std::fill(delay_.begin(), delay_.end(), 0.0);
    delayPos_ = 0;
    std::fill(hist_.begin(), hist_.end(), 0.0f);
    std::fill(mids_.begin(), mids_.end(), 0.0f);
    std::fill(peaks_.begin(), peaks_.end(), 0.0);
    histPos_ = midPos_ = peakPos_ = 0;
    hot_ = 0;
    live_ = true;  // all zeros, as the frames before the stream
    rearm_ = false;
    prevPeak_ = 0.0;
    std::fill(box_.begin(), box_.end(), 1.0);
    pos_ = 0;
    sum_ = static_cast<double>(box_.size());
    lap_ = 0.0;
    dqHead_ = dqSize_ = 0;
    frame_ = 0;
    h_ = 1.0;
    g_ = 1.0;
}

void Limiter::setParams(const ChainParams& in) {
    const ChainParams p = clamp(in);
    const double c = std::pow(10.0, static_cast<double>(p.limCeilingDb) / 20.0);
    if (c == ceil_) return;
    ceil_ = c;
    skipAt_ = ceil_ / skipBound_;
    // Samples already in the window were tested against the old threshold: detect until they have
    // all left it.
    rearm_ = true;
}

float Limiter::grDb() const { return g_ < 1.0 ? static_cast<float>(20.0 * std::log10(g_)) : 0.0f; }

void Limiter::process(double* const* ch, int nCh, int n) {
    nCh = std::min(nCh, maxCh_);
    if (n <= 0 || nCh <= 0 || box_.empty()) return;
    constexpr size_t W2 = 2 * kWin, P = kDetDelay + 1;
    constexpr size_t kMask = kMids - 1;
    const size_t L = box_.size();
    const size_t LD = L + kDetDelay;  // delay line length
    const size_t W = dqVal_.size();   // L + 1
    const double len = static_cast<double>(L);
    // State in locals for the block: the compiler must assume a store to ch[c][k] or the rings
    // could change a member, so member state would go through memory on every frame.
    const bool all = detectAlways_;
    const double ceiling = ceil_, release = release_, skipAt = all ? -1.0 : skipAt_;
    const bool keepHist = keepHist_;
    double* const delay = delay_.data();
    float* const hist = hist_.data();
    float* const mids = mids_.data();
    double* const peaks = peaks_.data();
    double* const box = box_.data();
    uint64_t* const dqFrame = dqFrame_.data();
    double* const dqVal = dqVal_.data();
    size_t pos = pos_, delayPos = delayPos_, histPos = histPos_, midPos = midPos_, peakPos = peakPos_;
    size_t dqHead = dqHead_, dqSize = dqSize_;
    uint64_t frame = frame_;
    double sum = sum_, lap = lap_, h = h_, g = g_, prevPeak = prevPeak_;
    int hot = hot_;
    bool live = live_, rearm = rearm_;
    // dqHead < W and dqSize <= W - 1 where this is used, so one conditional subtraction is the
    // modulo (an integer division per frame was a measurable part of the stage).
    auto wrap = [W](size_t i) { return i >= W ? i - W : i; };
    for (int k = 0; k < n; ++k) {
        double peakNew = 0.0;
        for (int c = 0; c < nCh; ++c) peakNew = std::max(peakNew, std::fabs(ch[c][k]));
        // The frame whose gain is decided now, m, is kDetDelay frames older than the newest, n.
        peaks[peakPos] = peakNew;
        peakPos = peakPos + 1 == P ? 0 : peakPos + 1;
        const double peakM = peaks[peakPos];

        double next = 0.0;
        // Cold (nothing in the window can reach the ceiling, the usual case) costs only this test.
        if (hot > 0 || peakNew > skipAt || rearm || keepHist) {
            bool wake = false;
            if (peakNew > skipAt || rearm) {
                if (hot == 0) {
                    // Waking up: the history may be stale, and the half points before this one were
                    // not computed. The delay line holds the frames n - 1 back to n - (L + D).
                    if (!live) {
                        for (size_t a = 1; a < static_cast<size_t>(kWin); ++a) {
                            const size_t from = delayPos >= a ? delayPos - a : delayPos + LD - a;
                            const size_t to = histPos >= a ? histPos - a : histPos + kWin - a;
                            for (int c = 0; c < nCh; ++c) {
                                const float v = static_cast<float>(delay[static_cast<size_t>(c) * LD + from]);
                                float* const ring = hist + static_cast<size_t>(c) * W2;
                                ring[to] = ring[to + kWin] = v;
                            }
                        }
                    }
                    wake = true;
                }
                hot = kWin;
                rearm = false;
            }
            const bool detecting = hot > 0;
            if (detecting) --hot;
            // Each history ring holds its last kWin frames twice over, so any run of them is
            // contiguous: frame n - a sits at histPos + kWin - a.
            const size_t newest = histPos + kWin;
            for (int c = 0; c < nCh; ++c) {
                float* const ring = hist + static_cast<size_t>(c) * W2;
                const float x = static_cast<float>(ch[c][k]);
                ring[histPos] = ring[newest] = x;
                if (!detecting) continue;
                // Half points: the newest is the one after frame n - kHalf1, from frames
                // n - 2 kHalf1 + 1 .. n; on waking also the 4 before it, which the quarter points need.
                float* const mid = mids + static_cast<size_t>(c) * kMids;
                if (wake)
                    for (size_t a = 4; a > 0; --a)
                        mid[(midPos - a) & kMask] = halfPoint(ring + newest - a - (2 * kHalf1 - 1), ring[newest - a], tap1_);
                mid[midPos] = halfPoint(ring + newest - (2 * kHalf1 - 1), x, tap1_);
                // The 2x grid around m: x[m-2], mid, x[m-1], mid, x[m], mid, x[m+1], mid, x[m+2], mid.
                float z[10];
                for (int i = 0; i < 5; ++i) {
                    z[2 * i] = ring[newest - kDetDelay - 2 + i];
                    z[2 * i + 1] = mid[(midPos - 4 + i) & kMask];
                }
                // The 4x grid from 1/4 before x[m] to x[m+1].
                const float q[6] = {quarterPoint(z, tap2_), z[4], quarterPoint(z + 1, tap2_), z[5],
                                    quarterPoint(z + 2, tap2_), z[6]};
                float topF = 0.0f;
                for (const float v : q) topF = std::max(topF, std::fabs(v));
                double top = topF;
                // Refine each crest (a local maximum of |.| at points 1 .. 4) that the cap could lift
                // over both the grid's own top and the ceiling; any other refinement changes nothing.
                if (all || top * kRefineCap > ceiling)
                    for (int i = 1; i < 5; ++i) {
                        const double b = std::fabs(q[i]);
                        if ((all || b * kRefineCap > top) && b >= std::fabs(q[i - 1]) && b >= std::fabs(q[i + 1]))
                            top = std::max(top, crest(q[i - 1], q[i], q[i + 1]));
                    }
                next = std::max(next, top);
            }
            if (detecting) midPos = (midPos + 1) & kMask;
            histPos = histPos + 1 == static_cast<size_t>(kWin) ? 0 : histPos + 1;
            live = true;
        } else {
            live = false;  // the history stops here; waking refills it from the delay line
        }

        // Both intervals around x[m]: then the gains of both frames around an inter-sample peak
        // hold it, not just the one before it.
        const double peak = std::max(peakM, std::max(prevPeak, next));
        prevPeak = next;
        // Exactly 1.0 at or below the ceiling (and always before setParams, ceil_ = +inf).
        const double r = peak > ceiling ? ceiling / peak : 1.0;

        // Sliding minimum of r over frames [frame_ - L, frame_]: L + 1 frames is the shortest window
        // that holds the ceiling, because the boxcar's newest term must already see the frame
        // leaving the delay now. Expiring first keeps at most L entries before the push, so the
        // ring of L + 1 slots never overflows.
        if (dqSize && dqFrame[dqHead] + W <= frame) {
            dqHead = dqHead + 1 == W ? 0 : dqHead + 1;
            --dqSize;
        }
        while (dqSize) {
            const size_t back = wrap(dqHead + dqSize - 1);
            if (dqVal[back] < r) break;
            --dqSize;
        }
        const size_t slot = wrap(dqHead + dqSize);
        dqFrame[slot] = frame;
        dqVal[slot] = r;
        ++dqSize;
        ++frame;
        const double m = dqVal[dqHead];

        h = std::min(m, m + release * (h - m));
        if (m - h < kSnap) h = m;

        // Subtract-add keeps the boxcar sum O(1); at every wrap the sum is replaced by the exact
        // sum of the lap just written (the whole ring), so rounding never accumulates.
        sum += h - box[pos];
        lap += h;
        box[pos] = h;
        // Division, not a multiply by 1/L: L * (1/L) is not always exactly 1.0 in doubles, and
        // unity gain must stay exact.
        const double gLook = sum / len;

        // Output clamp: the exact last-stage guarantee. The lookahead gain holds the ceiling only
        // up to rounding (a few ulps over), and frames already in the delay when the ceiling is
        // lowered were gained for the old one. Scaling the delayed frame's own peak to at most the
        // current ceiling fixes both; the nudge loop makes rOut * peakOut <= ceil_ hold after
        // rounding (a few ulp steps at most: the quotient is already within half an ulp of exact),
        // and rounded multiplication is monotonic, so every channel (|x| <= peakOut, gain <= rOut)
        // lands <= ceil_. At or below the ceiling rOut is exactly 1.0 and changes nothing.
        double peakOut = 0.0;
        for (int c = 0; c < nCh; ++c) peakOut = std::max(peakOut, std::fabs(delay[static_cast<size_t>(c) * LD + delayPos]));
        double rOut = peakOut > ceiling ? ceiling / peakOut : 1.0;
        while (rOut * peakOut > ceiling) rOut = std::nextafter(rOut, 0.0);
        g = std::min(gLook, rOut);

        for (int c = 0; c < nCh; ++c) {
            double& d = delay[static_cast<size_t>(c) * LD + delayPos];
            const double delayed = d;
            d = ch[c][k];
            ch[c][k] = g * delayed;
        }
        if (++delayPos == LD) delayPos = 0;
        if (++pos == L) {
            pos = 0;
            sum = lap;
            lap = 0.0;
        }
    }
    pos_ = pos;
    delayPos_ = delayPos;
    histPos_ = histPos;
    midPos_ = midPos;
    peakPos_ = peakPos;
    hot_ = hot;
    live_ = live;
    rearm_ = rearm;
    prevPeak_ = prevPeak;
    dqHead_ = dqHead;
    dqSize_ = dqSize;
    frame_ = frame;
    sum_ = sum;
    lap_ = lap;
    h_ = h;
    g_ = g;
}

}  // namespace om::dsp
