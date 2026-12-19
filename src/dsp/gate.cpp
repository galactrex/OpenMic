#include "dsp/gate.h"

#include <algorithm>
#include <cmath>

namespace om::dsp {

namespace {

constexpr double kDetectMs = 10.0;
constexpr double kHysteresisDb = 4.0;
// Hold as heard from the end of the sound: the detector reads the sound for one window after it
// ends, so the counter itself runs for the rest.
constexpr double kHoldMs = 120.0 - kDetectMs;
constexpr double kAttackMs = 1.0;
constexpr double kReleaseMs = 250.0;
constexpr double kFloorDb = -200.0;  // detector level for silence (never log10(0))
constexpr double kDbToNeper = 0.11512925464970229;  // ln(10) / 20

double onePole(double ms, double fs) { return std::exp(-1.0 / (ms * 0.001 * fs)); }

}  // namespace

void Gate::prepare(double fs, int) {
    fs_ = fs > 0 ? fs : 48000.0;
    const size_t win = static_cast<size_t>(std::max(1L, std::lround(kDetectMs * 0.001 * fs_)));
    ring_.assign(win, 0.0);
    holdLen_ = static_cast<int>(std::lround(kHoldMs * 0.001 * fs_));
    attack_ = onePole(kAttackMs, fs_);
    release_ = onePole(kReleaseMs, fs_);
    primed_ = false;
    reset();
}

void Gate::reset() {
    std::fill(ring_.begin(), ring_.end(), 0.0);
    pos_ = 0;
    sum_ = lap_ = 0.0;
    open_ = false;
    hold_ = 0;
    gr_ = 0.0;
}

void Gate::setParams(const ChainParams& in) {
    const ChainParams p = clamp(in);
    threshDb_ = p.gateThreshDb;
    rangeDb_ = p.gateRangeDb;
    closeDb_ = threshDb_ - kHysteresisDb;
    // Mean power above which 10 log10(power) >= closeDb_ for certain. The guard factor puts it
    // 4.3e-6 dB above the threshold, far beyond the rounding of log10 and pow (about 1e-13 dB at
    // these levels), so the shortcut in process() never decides differently from the log.
    closePowHi_ = std::pow(10.0, closeDb_ / 10.0) * (1.0 + 1e-6);
    primed_ = true;
}

void Gate::process(double* const* ch, int nCh, int n) {
    if (!primed_ || n <= 0 || nCh <= 0 || ring_.empty()) return;
    const size_t win = ring_.size();
    const double invWin = 1.0 / static_cast<double>(win);
    // State in locals for the block: the compiler must assume a store to ch[c][k] or the ring
    // could change a member, so member state would go through memory on every sample.
    double* const ring = ring_.data();
    size_t pos = pos_;
    double sum = sum_, lap = lap_, gr = gr_;
    bool open = open_;
    int hold = hold_;
    const double threshDb = threshDb_, rangeDb = rangeDb_, closeDb = closeDb_, closePowHi = closePowHi_;
    const double attack = attack_, release = release_;
    const int holdLen = holdLen_;
    for (int k = 0; k < n; ++k) {
        double pw = 0.0;
        for (int c = 0; c < nCh; ++c) pw = std::max(pw, ch[c][k] * ch[c][k]);

        // Subtract-add keeps the window sum O(1); at every wrap the sum is replaced by the exact
        // sum of the lap just written (which is the whole ring), so rounding never accumulates.
        sum += pw - ring[pos];
        lap += pw;
        ring[pos] = pw;
        if (++pos == win) {
            pos = 0;
            sum = lap;
            lap = 0.0;
        }
        const double meanPow = std::max(sum, 0.0) * invWin;
        // While open, the level only feeds the comparison with the close threshold. Clearly above
        // it (the common case while talking) the answer is known without the log.
        const bool surelyAbove = open && meanPow > closePowHi;
        const double levelDb =
            surelyAbove ? 0.0 : meanPow > 0.0 ? std::max(kFloorDb, 10.0 * std::log10(meanPow)) : kFloorDb;

        if (!open) {
            if (levelDb >= threshDb) {
                open = true;
                hold = holdLen;
            }
        } else {
            // Re-armed by the detector, not by single samples: noise a few dB under the close
            // threshold still has peaks above it, which would hold the gate open forever.
            if (surelyAbove || levelDb >= closeDb) {
                hold = holdLen;
            } else if (--hold <= 0) {
                open = false;
            }
        }

        // Closed: the slow coefficient both ways, so the expander follows the average room level;
        // a fast rise here would track every upward swing of the 10 ms detector.
        const double target = open ? 0.0 : std::max(rangeDb, levelDb - threshDb);
        gr = target + (gr - target) * (open ? attack : release);
        if (std::fabs(gr - target) < 1e-9) gr = target;  // lands exactly, so 0 dB is bit-exact

        if (gr != 0.0) {
            const double g = std::exp(gr * kDbToNeper);
            for (int c = 0; c < nCh; ++c) ch[c][k] *= g;
        }
    }
    pos_ = pos;
    sum_ = sum;
    lap_ = lap;
    gr_ = gr;
    open_ = open;
    hold_ = hold;
}

}  // namespace om::dsp
