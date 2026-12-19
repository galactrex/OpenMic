#include "dsp/chain.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace om::dsp {

namespace {

constexpr double kMinFs = 8000.0, kMaxFs = 384000.0;
constexpr int kMaxChannels = 32;
constexpr int kMaxFramesLimit = 1 << 18;
constexpr double kGainSmoothMs = 20.0;
constexpr double kBypassMs = 10.0;
constexpr double kFloorDb = -120.0;

double toDb(double lin) { return lin > 0.0 ? std::max(kFloorDb, 20.0 * std::log10(lin)) : kFloorDb; }

// The stages report an idle reduction as -0.0, which a meter prints as "-0.0".
float grTap(float gr) { return gr + 0.0f; }

// std::isfinite(float) is a call into the CRT (_fdclass) with MSVC, once per input sample here.
// A float is finite exactly when its exponent bits are not all ones.
bool finiteBits(float v) { return (std::bit_cast<uint32_t>(v) & 0x7F800000u) != 0x7F800000u; }

}  // namespace

namespace detail {

bool allFinite(const double* const* ch, int nCh, int n) {
    // x * 0 is 0 for every finite x and NaN for NaN and +-Inf, so one compare per channel is
    // enough and the loop stays branch-free. Four sums, because one is a chain of dependent adds
    // that ran this check at a quarter of the speed; a NaN in any of them still reaches the test.
    for (int c = 0; c < nCh; ++c) {
        const double* x = ch[c];
        double a0 = 0.0, a1 = 0.0, a2 = 0.0, a3 = 0.0;
        int k = 0;
        for (; k + 4 <= n; k += 4) {
            a0 += x[k] * 0.0;
            a1 += x[k + 1] * 0.0;
            a2 += x[k + 2] * 0.0;
            a3 += x[k + 3] * 0.0;
        }
        for (; k < n; ++k) a0 += x[k] * 0.0;
        const double acc = (a0 + a1) + (a2 + a3);
        if (acc != acc) return false;
    }
    return true;
}

}  // namespace detail

bool Chain::prepare(double fs, int nCh, int maxFrames) {
    prepared_ = false;
    nCh_ = 0;
    if (!(fs >= kMinFs && fs <= kMaxFs) || nCh < 1 || nCh > kMaxChannels || maxFrames < 1 ||
        maxFrames > kMaxFramesLimit)
        return false;
    nCh_ = nCh;
    maxFrames_ = maxFrames;

    eq_.prepare(fs, nCh);
    gate_.prepare(fs, nCh);
    ess_.prepare(fs, nCh);
    comp_.prepare(fs, nCh);
    lim_.prepare(fs, nCh);

    const size_t block = static_cast<size_t>(nCh) * static_cast<size_t>(maxFrames);
    wet_.assign(block, 0.0);
    dry_.assign(block, 0.0);
    wetCh_.resize(static_cast<size_t>(nCh));
    for (int c = 0; c < nCh; ++c) wetCh_[static_cast<size_t>(c)] = wet_.data() + static_cast<size_t>(c) * maxFrames;
    delay_.assign(static_cast<size_t>(nCh) * static_cast<size_t>(lim_.latencyFrames()), 0.0);

    gainDb_.setTimeMs(kGainSmoothMs, fs);
    xfLen_ = std::max(1, static_cast<int>(std::lround(kBypassMs * 0.001 * fs)));
    clipCount_ = 0;

    // Every stage passes audio through untouched until its first setParams after prepare.
    setParams(params_);
    prepared_ = true;
    reset();
    return true;
}

void Chain::setParams(const ChainParams& in) {
    params_ = clamp(in);
    eq_.setParams(params_);
    gate_.setParams(params_);
    ess_.setParams(params_);
    comp_.setParams(params_);
    lim_.setParams(params_);
    gainDb_.setTarget(params_.outGainDb);
    if (fresh_) reset();
}

void Chain::setBypass(bool on) {
    bypass_ = on;
    if (fresh_) reset();
}

void Chain::reset() {
    if (!prepared_) return;
    eq_.reset();
    gate_.reset();
    ess_.reset();
    comp_.reset();
    lim_.reset();
    std::fill(delay_.begin(), delay_.end(), 0.0);
    delayPos_ = 0;
    gainDb_.reset(gainDb_.target());
    gainLin_ = std::pow(10.0, gainDb_.value() / 20.0);
    xfPos_ = wantWet() ? xfLen_ : 0;
    fresh_ = true;
    taps_ = MeterTaps{static_cast<float>(kFloorDb), static_cast<float>(kFloorDb), static_cast<float>(kFloorDb),
                      static_cast<float>(kFloorDb), 0.0f, 0.0f, 0.0f, 0.0f};
}

void Chain::process(const float* in, float* out, int nFrames) {
    if (!prepared_ || nFrames <= 0) return;
    fresh_ = false;
    inPeak_ = outPeak_ = inPow_ = outPow_ = 0.0;
    const size_t stride = static_cast<size_t>(nCh_);
    for (int done = 0; done < nFrames;) {
        const int n = std::min(maxFrames_, nFrames - done);
        runBlock(in + static_cast<size_t>(done) * stride, out + static_cast<size_t>(done) * stride, n);
        done += n;
    }
    const double count = static_cast<double>(nFrames) * nCh_;
    taps_.inPeakDb = static_cast<float>(toDb(inPeak_));
    taps_.inRmsDb = static_cast<float>(toDb(std::sqrt(inPow_ / count)));
    taps_.outPeakDb = static_cast<float>(toDb(outPeak_));
    taps_.outRmsDb = static_cast<float>(toDb(std::sqrt(outPow_ / count)));
    taps_.gateGrDb = grTap(gate_.grDb());
    taps_.essGrDb = grTap(ess_.grDb());
    taps_.compGrDb = grTap(comp_.grDb());
    taps_.limGrDb = grTap(lim_.grDb());
}

void Chain::runBlock(const float* in, float* out, int n) {
    const int nCh = nCh_;
    const size_t L = delay_.size() / static_cast<size_t>(nCh);
    double* const* ch = wetCh_.data();

    // Deinterleave and sanitise; the dry path takes the same clean input through its delay line.
    // Everything is read before anything is written, so in and out may share a buffer. The sums
    // and positions live in locals: with them in members, every store to the buffers would make
    // the compiler reload them.
    double* const delay = delay_.data();
    double* const dry = dry_.data();
    const size_t stride = static_cast<size_t>(maxFrames_);
    {
        double inPeak = inPeak_, inPow = inPow_;
        size_t delayPos = delayPos_;
        for (int k = 0; k < n; ++k) {
            for (int c = 0; c < nCh; ++c) {
                const float raw = in[static_cast<size_t>(k) * nCh + c];
                const double x = finiteBits(raw) ? static_cast<double>(raw) : 0.0;
                inPeak = std::max(inPeak, std::fabs(x));
                inPow += x * x;
                ch[c][k] = x;
                double& d = delay[static_cast<size_t>(c) * L + delayPos];
                dry[static_cast<size_t>(c) * stride + k] = d;
                d = x;
            }
            if (++delayPos == L) delayPos = 0;
        }
        inPeak_ = inPeak;
        inPow_ = inPow;
        delayPos_ = delayPos;
    }

    using detail::runGuarded;
    runGuarded(eq_, [](EqStage& s, double* const* c, int m, int f) { s.processRumble(c, m, f); }, ch, nCh, n);
    runGuarded(gate_, [](Gate& s, double* const* c, int m, int f) { s.process(c, m, f); }, ch, nCh, n);
    runGuarded(eq_, [](EqStage& s, double* const* c, int m, int f) { s.processBands(c, m, f); }, ch, nCh, n);
    runGuarded(ess_, [](DeEsser& s, double* const* c, int m, int f) { s.process(c, m, f); }, ch, nCh, n);
    runGuarded(comp_, [](Compressor& s, double* const* c, int m, int f) { s.process(c, m, f); }, ch, nCh, n);

    if (gainDb_.settled()) {
        const double g = gainLin_;
        for (int c = 0; c < nCh; ++c)
            for (int k = 0; k < n; ++k) ch[c][k] *= g;
    } else {
        for (int k = 0; k < n; ++k) {
            if (!gainDb_.settled()) gainLin_ = std::pow(10.0, gainDb_.next() / 20.0);
            for (int c = 0; c < nCh; ++c) ch[c][k] *= gainLin_;
        }
    }

    runGuarded(lim_, [](Limiter& s, double* const* c, int m, int f) { s.process(c, m, f); }, ch, nCh, n);

    const int xfTarget = wantWet() ? xfLen_ : 0;
    const double invXf = 1.0 / xfLen_;
    const int xfLen = xfLen_;
    int xfPos = xfPos_;
    double outPeak = outPeak_, outPow = outPow_;
    uint64_t clips = clipCount_;
    for (int k = 0; k < n; ++k) {
        if (xfPos != xfTarget) xfPos += xfPos < xfTarget ? 1 : -1;
        // Exactly 0 and 1 at the ends, so a settled path is a bit-exact copy of one side.
        const double w = xfPos == xfLen ? 1.0 : xfPos * invXf;
        for (int c = 0; c < nCh; ++c) {
            double wet = ch[c][k];
            if (std::fabs(wet) > 1.0) {  // the safety net; the limiter ceiling (<= 0 dBFS) should hold
                wet = wet > 0.0 ? 1.0 : -1.0;
                ++clips;
            }
            const double y = (1.0 - w) * dry[static_cast<size_t>(c) * stride + k] + w * wet;
            outPeak = std::max(outPeak, std::fabs(y));
            outPow += y * y;
            out[static_cast<size_t>(k) * nCh + c] = static_cast<float>(y);
        }
    }
    xfPos_ = xfPos;
    outPeak_ = outPeak;
    outPow_ = outPow;
    clipCount_ = clips;
}

}  // namespace om::dsp
