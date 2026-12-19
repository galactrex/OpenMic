#include "dsp/compressor.h"

#include <algorithm>
#include <cmath>

namespace om::dsp {

namespace {

constexpr double kKneeDb = 6.0;
constexpr double kSlowReleaseFactor = 12.0;
constexpr double kSustainMs = 300.0;    // fast path must hold below kSustainGrDb this long
constexpr double kSustainGrDb = 1.0;    // the slow path's charge condition, as a positive amount
constexpr double kTinyDb = 1e-12;       // detector states below this land on 0 (no endless tail)
constexpr double kDbToNeper = 0.11512925464970229;  // ln(10) / 20

double onePole(double ms, double fs) { return std::exp(-1.0 / (ms * 0.001 * fs)); }

double land(double v) { return v < kTinyDb ? 0.0 : v; }

// Smooth decoupled peak detector (Giannoulis et al. 2012): the release stage holds peaks, the
// attack stage smooths the rise. Works on the reduction as a positive dB amount.
inline double detect(double& hold, double& out, double in, double attack, double release) {
    hold = land(std::max(in, release * hold + (1.0 - release) * in));
    out = land(attack * out + (1.0 - attack) * hold);
    return out;
}

}  // namespace

void Compressor::prepare(double fs, int) {
    fs_ = fs > 0 ? fs : 48000.0;
    sustainLen_ = static_cast<int>(std::lround(kSustainMs * 0.001 * fs_));
    primed_ = false;
    reset();
}

void Compressor::reset() {
    fastHold_ = fast_ = slowHold_ = slow_ = 0.0;
    sustain_ = 0;
    gr_ = 0.0;
}

void Compressor::setParams(const ChainParams& in) {
    const ChainParams p = clamp(in);
    threshDb_ = p.compThreshDb;
    // Written as a slope, so ratio 1 gives exactly 0 dB in every branch of the curve.
    slope_ = 1.0 / static_cast<double>(p.compRatio) - 1.0;
    kneeLoLin_ = std::pow(10.0, (threshDb_ - kKneeDb / 2.0) / 20.0);
    attack_ = onePole(p.compAttackMs, fs_);
    release_ = onePole(p.compReleaseMs, fs_);
    slowRelease_ = onePole(kSlowReleaseFactor * p.compReleaseMs, fs_);
    primed_ = true;
}

void Compressor::process(double* const* ch, int nCh, int n) {
    if (!primed_ || n <= 0 || nCh <= 0) return;
    // State in locals for the block: the compiler must assume a store to ch[c][k] could change a
    // member double, so member state would go through memory on every sample.
    double fastHold = fastHold_, fastOut = fast_, slowHold = slowHold_, slowOut = slow_, gr = gr_;
    int sustain = sustain_;
    const double threshDb = threshDb_, slope = slope_, kneeLoLin = kneeLoLin_;
    const double attack = attack_, release = release_, slowRelease = slowRelease_;
    const int sustainLen = sustainLen_;
    // Three passes per chunk, each sample computed exactly as in one combined loop: the level
    // (log10) and the gain (exp) of a sample do not depend on the detector state, so taking them
    // out of the detectors' serial loop lets the CPU overlap those calls instead of waiting on them.
    for (int pos = 0; pos < n; pos += kChunk) {
        const int len = std::min(kChunk, n - pos);
        for (int k = 0; k < len; ++k) {
            double peak = 0.0;
            for (int c = 0; c < nCh; ++c) peak = std::max(peak, std::fabs(ch[c][pos + k]));
            // Static curve (paper eq. 4, 6 dB quadratic knee) as a positive reduction amount. Below
            // the knee no log is taken (so never log10(0)), and the quiet case costs no transcendental.
            double want = 0.0;
            if (peak > kneeLoLin) {
                const double over = 20.0 * std::log10(peak) - threshDb;
                want = 2.0 * over > kKneeDb
                           ? -slope * over
                           : -slope * (over + kKneeDb / 2.0) * (over + kKneeDb / 2.0) / (2.0 * kKneeDb);
            }
            want_[k] = want;
        }
        for (int k = 0; k < len; ++k) {
            const double want = want_[k];
            const double fast = detect(fastHold, fastOut, want, attack, release);
            if (fast > kSustainGrDb) {
                sustain = std::min(sustain + 1, sustainLen + 1);
            } else {
                sustain = 0;
            }
            const double slow = detect(slowHold, slowOut, sustain > sustainLen ? want : 0.0, attack, slowRelease);
            gr = -std::max(fast, slow);
            grs_[k] = gr;
        }
        for (int k = 0; k < len; ++k) {
            if (grs_[k] != 0.0) {
                const double g = std::exp(grs_[k] * kDbToNeper);
                for (int c = 0; c < nCh; ++c) ch[c][pos + k] *= g;
            }
        }
    }
    fastHold_ = fastHold;
    fast_ = fastOut;
    slowHold_ = slowHold;
    slow_ = slowOut;
    sustain_ = sustain;
    gr_ = gr;
}

}  // namespace om::dsp
