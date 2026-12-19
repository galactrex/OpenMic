// Matched second-order filters after Martin Vicanek, "Matched Second Order Digital
// Filters" (2016), with one documented extension (see "Numerator" below).
//
// Analog prototypes (RBJ Audio EQ Cookbook, normalised s = j f/f0, A = 10^(gainDb/40)):
//   Bell      H(s) = (s^2 + s A/Q + 1) / (s^2 + s/(A Q) + 1)
//   LowShelf  H(s) = A (s^2 + s sqrt(A)/Q + A) / (A s^2 + s sqrt(A)/Q + 1)
//   HighShelf H(s) = A (A s^2 + s sqrt(A)/Q + 1) / (s^2 + s sqrt(A)/Q + A)
//   LowCut    H(s) = s^2 / (s^2 + s/Q + 1)         (2nd-order high-pass)
//   HighCut   H(s) = 1   / (s^2 + s/Q + 1)         (2nd-order low-pass)
//
// Method:
// 1. Poles (Vicanek sec. 2, "matched z-transform"/impulse invariance): the analog poles
//    s = w0(-q +- sqrt(q^2-1)), q = 1/(2 Qp), map exactly to z = exp(s T):
//      a2 = exp(-2 q w0),  a1 = -2 exp(-q w0) cos(sqrt(1-q^2) w0)   (q <= 1)
//                          a1 = -2 exp(-q w0) cosh(sqrt(q^2-1) w0)  (q > 1)
// 2. Magnitudes in Vicanek's phi basis: phi1 = sin^2(w/2), phi0 = 1 - phi1, phi2 = 4 phi0 phi1,
//      |A(e^jw)|^2 = A0 phi0 + A1 phi1 + A2 phi2,  A0 = (1+a1+a2)^2, A1 = (1-a1+a2)^2, A2 = -4 a2
//    and the same for the numerator with B0, B1, B2. |B|^2 is linear in (B0, B1, B2).
// 3. Numerator: the paper solves B0..B2 by matching the analog magnitude at a few points
//    (DC, f0 and Nyquist). That leaves up to ~1.5 dB error between those points for high f0
//    (measured: see task-2 report), which misses the 0.5 dB / 0.1 dB targets. Here B0 is
//    still matched exactly at DC, and B1, B2 are fitted to the analog magnitude over a fixed
//    18-point grid up to Nyquist by a weighted minimax fit (Lawson's iteratively reweighted
//    least squares, 6 fixed passes, 2 unknowns). Realtime-safe: stack only, no exceptions,
//    bounded fixed cost, deterministic. If the fit is not factorable, the paper's DC/f0/Nyquist
//    match is used instead.
// 4. Factorisation (Vicanek): W = (sqrt(B0)+sqrt(B1))/2, b0 = (W + sqrt(W^2+B2))/2,
//    b1 = (sqrt(B0)-sqrt(B1))/2, b2 = -B2/(4 b0). This root choice is minimum phase.
// 5. Cut bells, cut low shelves and boost high shelves are built as the inverse of the mirror
//    design (RBJ bells/shelves satisfy H(1/A) = 1/H(A)), so the exactly matched poles always
//    sit at the lower, sharper end and the fitted part is the inverted numerator.
// 6. LowCut keeps the exact double zero at DC; with only an overall gain left in the
//    numerator, its denominator |A|^2 is fitted the same way instead (A0 fixed by the analog
//    asymptote |H| -> (f/f0)^2), so its poles are fitted, not impulse-invariant. Fallback:
//    the paper's high-pass (matched poles, gain matched at f0).
#include "dsp/biquad.h"

#include <algorithm>
#include <cmath>

namespace om::dsp {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kFloor = 1e-30;  // -300 dB floor for log of a magnitude
constexpr int kLawsonPasses = 6;

double sq(double v) { return v * v; }

// |H(j x)|^2 of the analog prototypes, x = f/f0.
double analogMag2(BandType t, double x, double A, double q) {
    const double x2 = x * x;
    switch (t) {
        case BandType::Bell: {
            const double re2 = sq(1.0 - x2);
            return (re2 + sq(x * A / q)) / (re2 + sq(x / (A * q)));
        }
        case BandType::LowShelf: {
            const double im2 = sq(x * std::sqrt(A) / q);
            return A * A * (sq(A - x2) + im2) / (sq(1.0 - A * x2) + im2);
        }
        case BandType::HighShelf: {
            const double im2 = sq(x * std::sqrt(A) / q);
            return A * A * (sq(1.0 - A * x2) + im2) / (sq(A - x2) + im2);
        }
        case BandType::LowCut: return x2 * x2 / (sq(1.0 - x2) + sq(x / q));
        case BandType::HighCut: return 1.0 / (sq(1.0 - x2) + sq(x / q));
        default: return 1.0;
    }
}

using detail::Grid;
using detail::Phi;

Phi phiAt(double f, double fs) {
    const double s = std::sin(kPi * f / fs), c = std::cos(kPi * f / fs);
    return {c * c, s * s, 4.0 * c * c * s * s};
}

struct Poles {
    double a1, a2;
};

// Vicanek eq. for exactly matched (impulse-invariant) poles.
Poles matchedPoles(double fp, double qp, double fs) {
    const double w = 2.0 * kPi * fp / fs;
    const double q = 0.5 / qp;
    const double e = std::exp(-q * w);
    const double a1 = q <= 1.0 ? -2.0 * e * std::cos(std::sqrt(1.0 - q * q) * w)
                               : -2.0 * e * std::cosh(std::sqrt(q * q - 1.0) * w);
    return {a1, e * e};
}

double phiDot(double X0, double X1, double X2, const Phi& p) { return X0 * p.p0 + X1 * p.p1 + X2 * p.p2; }

// Vicanek factorisation of (X0, X1, X2) into a minimum-phase x0 + x1 z^-1 + x2 z^-2.
bool factor(double X0, double X1, double X2, double& x0, double& x1, double& x2) {
    if (!(X0 >= 0.0) || !(X1 >= 0.0)) return false;
    const double r0 = std::sqrt(X0), r1 = std::sqrt(X1);
    const double W = 0.5 * (r0 + r1);
    const double d = W * W + X2;
    if (!(d > 0.0) || !(W > 0.0)) return false;
    x0 = 0.5 * (W + std::sqrt(d));
    x1 = 0.5 * (r0 - r1);
    x2 = -X2 / (4.0 * x0);
    return std::isfinite(x0) && std::isfinite(x1) && std::isfinite(x2);
}

// Fixed fitting grid, at most kMaxPts = 18 points, stack only:
//  - 8 log-spaced points from min(Nyquist/1000, f0/4) up to Nyquist,
//  - 6 fixed points at {0.6, 0.75, 0.85, 0.9, 0.95, 1.0} x Nyquist (phi values precomputed),
//  - f0 x {1/sqrt2, 1, sqrt2} (weight faded to 0 near Nyquist, see edgeFade) and 5 kHz.
// Weights follow the accuracy targets (tolAt). The first log point min(Nyq/1000, f0/4) moves
// continuously with f0. Everything that depends on f0 is continuous, so the coefficients are.
constexpr int kLogPts = 8;
constexpr int kTopPts = 6;
constexpr double kTopFrac[kTopPts] = {0.6, 0.75, 0.85, 0.9, 0.95, 1.0};
// sin^2(pi/2 * kTopFrac[i])
constexpr double kTopPhi1[kTopPts] = {0.6545084971874737, 0.8535533905932737, 0.9455032620941839,
                                      0.9755282581475768, 0.9938441702975689, 1.0};
constexpr int kMaxPts = kLogPts + kTopPts + 3 + 1;
static_assert(kMaxPts == Grid::kMaxPts, "detail::Grid in biquad.h must hold the whole grid");

// Error weight vs frequency: 0.1 up to 5 kHz, x5 (0.5) above 5 kHz, x4 more (2.0) above
// 0.45 fs. Each step is a smoothstep ramp in log-log over [edge, 1.1 edge], so the weight of
// a point that moves with f0 changes continuously and without a kink (a hard step made the
// fit jump). The ramps sit above the edges so the brief's test zones keep their full weight.
double ramp(double f, double edge, double ratio) {
    if (f <= edge) return 1.0;
    if (f >= 1.1 * edge) return ratio;
    const double t = std::log(f / edge) / std::log(1.1);
    return std::pow(ratio, t * t * (3.0 - 2.0 * t));
}

double tolAt(double f, double fs) { return 0.1 * ramp(f, 5000.0, 5.0) * ramp(f, 0.45 * fs, 4.0); }

// Weight fade for points that move with f0: 1 up to 0.9 Nyquist, smoothly to 0 at Nyquist,
// so a point drifting towards Nyquist leaves the fit continuously instead of being dropped.
double edgeFade(double f, double ny) {
    if (f <= 0.9 * ny) return 1.0;
    if (f >= ny) return 0.0;
    const double t = (ny - f) / (0.1 * ny);  // 1 -> 0
    return t * t * (3.0 - 2.0 * t);          // smoothstep
}

void addPt(Grid& g, double f, double fs, double weight = 1.0) {
    const double s = std::sin(kPi * f / fs);
    const double p1 = s * s, p0 = 1.0 - p1;
    g.f[g.n] = f;
    g.phi[g.n] = {p0, p1, 4.0 * p0 * p1};
    g.invTol[g.n] = weight / tolAt(f, fs);
    ++g.n;
}

void buildGrid(double f0, double fs, Grid& g) {
    const double ny = 0.5 * fs;
    const double lo = std::min(ny * 1e-3, 0.25 * f0);
    const double ratio = std::pow(ny / lo, 1.0 / (kLogPts - 1));
    double f = lo;
    for (int i = 0; i < kLogPts; ++i, f *= ratio) addPt(g, i == kLogPts - 1 ? ny : f, fs);
    for (int i = 0; i < kTopPts; ++i) {
        const double p1 = kTopPhi1[i], p0 = 1.0 - p1, fr = kTopFrac[i] * ny;
        g.f[g.n] = fr;
        g.phi[g.n] = {p0, p1, 4.0 * p0 * p1};
        g.invTol[g.n] = 1.0 / tolAt(fr, fs);
        ++g.n;
    }
    const double mul[] = {0.70710678118654752, 1.0, 1.41421356237309505};
    for (double m : mul) addPt(g, std::min(f0 * m, ny), fs, edgeFade(f0 * m, ny));  // always 3 points
    if (5000.0 < ny) addPt(g, 5000.0, fs);  // depends on fs only
}

// The grid for (f0, fs): from the cache when it holds exactly that key, else built (into the
// cache when there is one, so the next call with the same f0 and fs reuses it).
const Grid& gridFor(double f0, double fs, Grid& local, DesignCache* cache) {
    if (!cache) {
        buildGrid(f0, fs, local);
        return local;
    }
    if (!(cache->f0 == f0 && cache->fs == fs)) {
        cache->grid = Grid{};
        buildGrid(f0, fs, cache->grid);
        cache->f0 = f0;
        cache->fs = fs;
    }
    return cache->grid;
}

// Fits P1, P2 of |P|^2 = P0 phi0 + P1 phi1 + P2 phi2 (P0 fixed) to the targets T, minimising
// the largest weighted relative error: Lawson iteration on weighted least squares, a fixed
// kLawsonPasses passes over the fixed grid (bounded cost, no allocation, deterministic).
// Solved in the basis phi1, -4 phi1^2 (phi2 = 4 phi1 - 4 phi1^2): phi1 and phi2 are almost
// parallel at low frequencies, which made the normal equations lose ~0.1 dB at low f0.
// u = P1 + 4 P2, v = P2.
enum class FitResult { None, Full, Truncated };

FitResult fitPhi(double P0, const Grid& g, const double* T, double& P1, double& P2) {
    const int n = g.n;
    double m1[kMaxPts], m2[kMaxPts], y[kMaxPts], w2[kMaxPts], v[kMaxPts];
    for (int i = 0; i < n; ++i) {
        const double invT = 1.0 / T[i];
        const Phi& p = g.phi[i];
        m1[i] = p.p1 * invT;
        m2[i] = -4.0 * p.p1 * p.p1 * invT;
        y[i] = 1.0 - P0 * p.p0 * invT;
        w2[i] = g.invTol[i] * g.invTol[i];
        v[i] = 1.0 / n;
    }
    int solves = 0;
    for (int pass = 0; pass < kLawsonPasses; ++pass) {
        double S11 = 0, S12 = 0, S22 = 0, R1 = 0, R2 = 0;
        for (int i = 0; i < n; ++i) {
            const double w = v[i] * w2[i];
            S11 += w * m1[i] * m1[i];
            S12 += w * m1[i] * m2[i];
            S22 += w * m2[i] * m2[i];
            R1 += w * m1[i] * y[i];
            R2 += w * m2[i] * y[i];
        }
        // Solve the 2x2 normal equations with column equilibration.
        if (!(S11 > 0.0) || !(S22 > 0.0)) break;
        const double d1 = std::sqrt(S11), d2 = std::sqrt(S22);
        const double r = S12 / (d1 * d2);
        const double det = 1.0 - r * r;
        if (!(det > 1e-14)) break;
        const double u1 = R1 / d1, u2 = R2 / d2;
        const double x1 = (u1 - r * u2) / det / d1;
        const double x2 = (u2 - r * u1) / det / d2;
        if (!std::isfinite(x1) || !std::isfinite(x2)) break;
        P1 = x1 - 4.0 * x2;
        P2 = x2;
        ++solves;
        if (pass == kLawsonPasses - 1) break;  // last solve: no reweighting needed
        double sum = 0;
        for (int i = 0; i < n; ++i) {
            v[i] *= std::fabs(m1[i] * x1 + m2[i] * x2 - y[i]) * g.invTol[i];
            sum += v[i];
        }
        if (!(sum > 0.0) || !std::isfinite(sum)) break;  // exact fit (or overflow): keep this solve
        const double inv = 1.0 / sum;
        for (int i = 0; i < n; ++i) v[i] *= inv;
    }
    if (solves == 0) return FitResult::None;
    return solves == kLawsonPasses ? FitResult::Full : FitResult::Truncated;
}

DesignPath pathOf(FitResult r) { return r == FitResult::Full ? DesignPath::Fit : DesignPath::FitTruncated; }

constexpr BiquadCoefs kIdentity{1.0, 0.0, 0.0, 0.0, 0.0};

bool usable(const BiquadCoefs& c) {
    return std::isfinite(c.b0) && std::isfinite(c.b1) && std::isfinite(c.b2) && std::isfinite(c.a1) &&
           std::isfinite(c.a2) && std::fabs(c.a2) < 1.0 && std::fabs(c.a1) < 1.0 + c.a2;
}

// LowCut: exact double zero at DC, denominator fitted (see header comment, item 6).
BiquadCoefs designLowCut(double f0, double q, double fs, DesignPath& path, DesignCache* cache) {
    Grid local;
    const Grid& g = gridFor(f0, fs, local, cache);
    double T[kMaxPts];
    for (int i = 0; i < g.n; ++i)
        T[i] = 16.0 * g.phi[i].p1 * g.phi[i].p1 / analogMag2(BandType::LowCut, g.f[i] / f0, 1.0, q);
    const double C0 = 16.0 * sq(sq(kPi * f0 / fs));  // analog asymptote |H| -> (f/f0)^2
    double C1 = 0, C2 = 0, c0 = 0, c1 = 0, c2 = 0;
    const FitResult r = fitPhi(C0, g, T, C1, C2);
    if (r != FitResult::None && factor(C0, C1, C2, c0, c1, c2)) {
        const double k = 1.0 / c0;
        const BiquadCoefs c{k, -2.0 * k, k, c1 / c0, c2 / c0};
        path = pathOf(r);
        if (usable(c)) return c;
    }
    path = DesignPath::PointMatch;
    // Fallback: Vicanek high-pass, matched poles, gain matched at f0.
    const Poles pl = matchedPoles(f0, q, fs);
    const Phi p = phiAt(f0, fs);
    const double A2 = phiDot(sq(1 + pl.a1 + pl.a2), sq(1 - pl.a1 + pl.a2), -4.0 * pl.a2, p);
    const double b0 = std::sqrt(A2) * q / (4.0 * p.p1);
    return {b0, -2.0 * b0, b0, pl.a1, pl.a2};
}

// Bell, shelves and HighCut: matched poles, fitted numerator. A is the gain actually
// designed (boost for bell/low shelf, cut for high shelf; the caller inverts if needed).
bool designMatched(BandType t, double f0, double A, double q, double fs, BiquadCoefs& out, DesignPath& path,
                   DesignCache* cache) {
    double fp = f0, qp = q;
    if (t == BandType::Bell) qp = A * q;
    if (t == BandType::LowShelf) fp = f0 / std::sqrt(A);
    if (t == BandType::HighShelf) fp = f0 * std::sqrt(A);
    const Poles pl = matchedPoles(fp, qp, fs);
    const double A0 = sq(1 + pl.a1 + pl.a2), A1 = sq(1 - pl.a1 + pl.a2), A2 = -4.0 * pl.a2;

    Grid local;
    const Grid& g = gridFor(f0, fs, local, cache);
    double T[kMaxPts];
    for (int i = 0; i < g.n; ++i) T[i] = analogMag2(t, g.f[i] / f0, A, q) * phiDot(A0, A1, A2, g.phi[i]);
    const double B0 = A0 * analogMag2(t, 0.0, A, q);  // DC matched exactly
    double B1 = 0, B2 = 0, b0 = 0, b1 = 0, b2 = 0;
    const FitResult r = fitPhi(B0, g, T, B1, B2);
    bool ok = r != FitResult::None && factor(B0, B1, B2, b0, b1, b2);
    path = pathOf(r);
    if (!ok) {
        path = DesignPath::PointMatch;
        // Fallback: Vicanek point match at DC, f0 and Nyquist.
        const Phi p = phiAt(f0, fs);
        B1 = A1 * analogMag2(t, 0.5 * fs / f0, A, q);
        B2 = (analogMag2(t, 1.0, A, q) * phiDot(A0, A1, A2, p) - B0 * p.p0 - B1 * p.p1) / p.p2;
        ok = factor(B0, B1, B2, b0, b1, b2);
    }
    if (!ok) return false;
    out = {b0, b1, b2, pl.a1, pl.a2};
    return true;
}

BiquadCoefs designImpl(BandType type, double fHz, double gainDb, double q, double fs, DesignPath& path,
                       DesignCache* cache) {
    path = DesignPath::Failed;
    if (!(fs > 0.0) || !std::isfinite(fs) || !std::isfinite(fHz) || !std::isfinite(q)) return kIdentity;
    if (type == BandType::Off) {
        path = DesignPath::Passthrough;
        return kIdentity;
    }
    const double f0 = std::clamp(fHz, 1.0, 0.45 * fs);  // keep poles well below Nyquist
    q = std::clamp(q, 0.05, 20.0);

    if (type == BandType::LowCut) return designLowCut(f0, q, fs, path, cache);
    if (type == BandType::HighCut) {
        BiquadCoefs c;
        if (!designMatched(type, f0, 1.0, q, fs, c, path, cache)) path = DesignPath::Failed;
        return c;
    }

    if (!std::isfinite(gainDb)) return kIdentity;
    gainDb = std::clamp(gainDb, -24.0, 24.0);
    if (std::fabs(gainDb) < 1e-6) {
        path = DesignPath::Passthrough;
        return kIdentity;
    }
    const double A = std::pow(10.0, gainDb / 40.0);
    // Design the variant whose poles sit lowest (boost bell / boost low shelf / cut high
    // shelf) and invert it for the other sign. Both sides tend to identity at 0 dB, so the
    // switch is continuous.
    const bool invert = (type == BandType::HighShelf) ? (A > 1.0) : (A < 1.0);
    BiquadCoefs c;
    if (!designMatched(type, f0, invert ? 1.0 / A : A, q, fs, c, path, cache)) {
        path = DesignPath::Failed;
        return kIdentity;
    }
    if (invert) c = {1.0 / c.b0, c.a1 / c.b0, c.a2 / c.b0, c.b1 / c.b0, c.b2 / c.b0};
    return c;
}

}  // namespace

BiquadCoefs design(BandType type, double fHz, double gainDb, double q, double fs, DesignPath* pathOut,
                   DesignCache* cache) {
    DesignPath path = DesignPath::Failed;
    const BiquadCoefs c = designImpl(type, fHz, gainDb, q, fs, path, cache);
    if (path != DesignPath::Passthrough && !usable(c)) path = DesignPath::Failed;
    if (pathOut) *pathOut = path;
    return path == DesignPath::Failed ? kIdentity : c;
}

double responseDb(const BiquadCoefs& c, double fHz, double fs) {
    if (!(fs > 0.0)) return 0.0;
    const Phi p = phiAt(fHz, fs);
    const double num = phiDot(sq(c.b0 + c.b1 + c.b2), sq(c.b0 - c.b1 + c.b2), -4.0 * c.b0 * c.b2, p);
    const double den = phiDot(sq(1.0 + c.a1 + c.a2), sq(1.0 - c.a1 + c.a2), -4.0 * c.a2, p);
    return 10.0 * std::log10(std::max(num, kFloor) / std::max(den, kFloor));
}

double analogResponseDb(BandType type, double fHz, double f0, double gainDb, double q) {
    if (type == BandType::Off) return 0.0;
    const double A = std::pow(10.0, gainDb / 40.0);
    return 10.0 * std::log10(std::max(analogMag2(type, fHz / f0, A, q), kFloor));
}

double Biquad::tick(double x) {
    const double y = c.b0 * x + c.b1 * x1 + c.b2 * x2 - c.a1 * y1 - c.a2 * y2;
    x2 = x1;
    x1 = x;
    y2 = y1;
    y1 = y;
    return y;
}

void Biquad::reset() { x1 = x2 = y1 = y2 = 0.0; }

}  // namespace om::dsp
