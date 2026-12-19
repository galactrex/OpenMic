#pragma once
// One-pole parameter smoother: value moves exponentially towards the target with
// time constant tau, so it covers 63.2 % (1 - 1/e) of a step after tau.
// Header-only, no allocation, real-time safe.
#include <cmath>

namespace om::dsp {

struct Smoother {
    // Jump to v with no glide.
    void reset(double v) {
        value_ = v;
        target_ = v;
    }
    void setTarget(double v) { target_ = v; }
    // Time constant in milliseconds at sample rate fs. ms <= 0 (or bad fs) = instant.
    void setTimeMs(double ms, double fs) {
        const double n = ms * 0.001 * fs;  // tau in samples
        coef_ = (n > 0.0 && std::isfinite(n)) ? std::exp(-1.0 / n) : 0.0;
        powN_ = 0;  // coef_ changed: the cached power is stale
    }
    // Advance one sample and return the new value.
    double next() {
        value_ = target_ + (value_ - target_) * coef_;
        snap();
        return value_;
    }
    // Advance n samples at once in closed form; equals n calls to next() up to rounding
    // (and up to when snap() lands on the target).
    double step(int n) {
        if (n <= 0) return value_;
        // The EQ steps every smoother by the same n every 32 samples; pow(coef_, n) is a pure
        // function of both, so the cached value is the very value pow would return.
        if (n != powN_) {
            powN_ = n;
            pow_ = std::pow(coef_, n);
        }
        value_ = target_ + (value_ - target_) * pow_;
        snap();
        return value_;
    }
    double value() const { return value_; }
    double target() const { return target_; }
    bool settled() const { return value_ == target_; }

private:
    // Lands exactly on the target once within 1e-9 (relative, floor 1e-9 absolute),
    // so settled() becomes true and the tail never decays into denormals.
    void snap() {
        const double tolAbs = 1e-9 * (std::fabs(target_) > 1.0 ? std::fabs(target_) : 1.0);
        if (std::fabs(value_ - target_) <= tolAbs) value_ = target_;
    }

    double value_ = 0.0;
    double target_ = 0.0;
    double coef_ = 0.0;
    int powN_ = 0;       // n of pow_ (0 = none)
    double pow_ = 1.0;   // pow(coef_, powN_)
};

}  // namespace om::dsp
