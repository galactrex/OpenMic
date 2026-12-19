#pragma once
// Second-order filters for the EQ, rumble cut and de-esser stages.
#include "dsp/params.h"

namespace om::dsp {

struct BiquadCoefs {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;  // a0 normalised to 1
};

// Which branch design() took. Fit is the normal path for every in-range setting; the others
// exist for odd inputs and are counted by the tests (a switch between paths is a step).
enum class DesignPath : uint8_t {
    Passthrough,   // Off, or a 0 dB bell/shelf: exact identity on purpose
    Fit,           // matched poles + full fixed-pass fit
    FitTruncated,  // fit stopped early (degenerate normal equations); result still used
    PointMatch,    // closed-form fallback (Vicanek point match / paper high-pass)
    Failed,        // bad input or nothing usable: identity
};

namespace detail {
struct Phi {
    double p0, p1, p2;
};
// The fitting grid of design() (see biquad.cpp). It depends on f0 and fs only.
struct Grid {
    static constexpr int kMaxPts = 18;
    int n = 0;
    double f[kMaxPts];
    Phi phi[kMaxPts];
    double invTol[kMaxPts];  // 1 / error weight, proportional to the dB target there
};
}  // namespace detail

// Optional scratch for design(), one per filter that is redesigned over and over. It keeps the
// fitting grid of the last call, which depends on f0 and fs only, so a filter whose gain or Q
// glides at a fixed frequency skips rebuilding it (about a quarter of the cost of a call). The
// grid is a pure function of (f0, fs), so results are bit-identical with or without the cache.
struct DesignCache {
    double f0 = -1.0, fs = -1.0;  // key of `grid`; -1 = empty (design() never uses f0 < 1)
    detail::Grid grid;
};

// Realtime-safe: no allocation, no exceptions, fixed bounded cost, deterministic.
BiquadCoefs design(BandType type, double fHz, double gainDb, double q, double fs, DesignPath* path = nullptr,
                   DesignCache* cache = nullptr);
double responseDb(const BiquadCoefs& c, double fHz, double fs);
double analogResponseDb(BandType type, double fHz, double f0, double gainDb, double q);

struct Biquad {
    BiquadCoefs c;
    double x1 = 0, x2 = 0, y1 = 0, y2 = 0;
    double tick(double x);
    void reset();
};

}  // namespace om::dsp
