#pragma once
// Two channels of doubles in one register, for the per-sample filter loops (EQ, rumble cut,
// de-esser), which are bound by the latency of their recursions: one packed instruction advances
// two channels for the price of one. Internal to omdsp.
//
// Exactness: every operation is the IEEE operation the scalar code does (SSE2 add/sub/mul/compare
// per lane; x64 code without /arch:AVX2 has no FMA contraction), applied in the same order, so a
// lane computes bit for bit what the scalar double code computes. Kernels are templates over the
// lane type, so the scalar path (an odd last channel) runs the very same expression.
//
// SSE2 is part of the x64 baseline; elsewhere Lane2 falls back to two plain doubles.
#if defined(_M_X64) || defined(__x86_64__) || defined(__SSE2__)
#include <emmintrin.h>
#define OM_DSP_SSE2 1
#endif

#include <cmath>

namespace om::dsp::lanes {

// One channel: plain double. flushTiny matches `if (std::fabs(y) < t) y = 0.0;`.
inline double splat1(double v) { return v; }
inline double flushTiny(double y, double t) { return std::fabs(y) < t ? 0.0 : y; }

#if OM_DSP_SSE2
struct Lane2 {
    __m128d v;
};
inline Lane2 operator+(Lane2 a, Lane2 b) { return {_mm_add_pd(a.v, b.v)}; }
inline Lane2 operator-(Lane2 a, Lane2 b) { return {_mm_sub_pd(a.v, b.v)}; }
inline Lane2 operator*(Lane2 a, Lane2 b) { return {_mm_mul_pd(a.v, b.v)}; }
inline Lane2 splat2(double v) { return {_mm_set1_pd(v)}; }
inline Lane2 load2(double a, double b) { return {_mm_set_pd(b, a)}; }  // lane 0 = a
inline double lane0(Lane2 x) { return _mm_cvtsd_f64(x.v); }
inline double lane1(Lane2 x) { return _mm_cvtsd_f64(_mm_unpackhi_pd(x.v, x.v)); }
// |y| < t compares false for NaN, so NaN stays NaN; -0.0 becomes +0.0, as in the scalar form.
inline Lane2 flushTiny(Lane2 y, double t) {
    const __m128d mag = _mm_andnot_pd(_mm_set1_pd(-0.0), y.v);
    return {_mm_andnot_pd(_mm_cmplt_pd(mag, _mm_set1_pd(t)), y.v)};
}
#else
struct Lane2 {
    double a, b;
};
inline Lane2 operator+(Lane2 x, Lane2 y) { return {x.a + y.a, x.b + y.b}; }
inline Lane2 operator-(Lane2 x, Lane2 y) { return {x.a - y.a, x.b - y.b}; }
inline Lane2 operator*(Lane2 x, Lane2 y) { return {x.a * y.a, x.b * y.b}; }
inline Lane2 splat2(double v) { return {v, v}; }
inline Lane2 load2(double a, double b) { return {a, b}; }
inline double lane0(Lane2 x) { return x.a; }
inline double lane1(Lane2 x) { return x.b; }
inline Lane2 flushTiny(Lane2 y, double t) { return {flushTiny(y.a, t), flushTiny(y.b, t)}; }
#endif

// Uniform access for kernels templated on the lane type.
template <class V>
struct Ops;
template <>
struct Ops<double> {
    static constexpr int kWidth = 1;
    static double splat(double v) { return v; }
    static double load(const double* const* ch, int c, int k) { return ch[c][k]; }
    static void store(double* const* ch, int c, int k, double v) { ch[c][k] = v; }
    static double get(double v, int) { return v; }
    static double make(const double* v) { return v[0]; }
};
template <>
struct Ops<Lane2> {
    static constexpr int kWidth = 2;
    static Lane2 splat(double v) { return splat2(v); }
    static Lane2 load(const double* const* ch, int c, int k) { return load2(ch[c][k], ch[c + 1][k]); }
    static void store(double* const* ch, int c, int k, Lane2 v) {
        ch[c][k] = lane0(v);
        ch[c + 1][k] = lane1(v);
    }
    static double get(Lane2 v, int i) { return i == 0 ? lane0(v) : lane1(v); }
    static Lane2 make(const double* v) { return load2(v[0], v[1]); }
};

}  // namespace om::dsp::lanes
