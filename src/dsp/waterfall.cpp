#include "dsp/waterfall.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace om::dsp {

const float WaterfallAnalyzer::kPrintDbOffset = -6.5f;

WaterfallAnalyzer::WaterfallAnalyzer()
    : fft_(kFftSize), window_(kFftSize), history_(kFftSize), frame_(kFftSize), power_(kFftSize / 2),
      rows_(size_t(kRows) * kBins, kFloorDb), spectrum_(kFftSize / 2 + 1), binFreq_(kBins) {
    constexpr double kPi = 3.14159265358979323846;
    double sum = 0;
    for (int i = 0; i < kFftSize; ++i) {
        // The concept's window: symmetric Hann.
        window_[size_t(i)] = float(0.5 - 0.5 * std::cos(2.0 * kPi * i / (kFftSize - 1)));
        sum += window_[size_t(i)];
    }
    // A sine of amplitude A peaks at A * sum(w) / 2: dividing by that reads full scale as 0 dBFS.
    refDb_ = 20.0 * std::log10(sum / 2.0);
    for (int y = 0; y < kBins; ++y) binFreq_[size_t(y)] = kFMin * std::pow(kFMax / kFMin, double(y) / (kBins - 1));
    prepare(48000.0);
}

void WaterfallAnalyzer::prepare(double fs) {
    fs_ = fs > 0.0 ? fs : 48000.0;
    hop_ = size_t(std::max(1L, std::lround(kHopSec * fs_)));
    std::fill(history_.begin(), history_.end(), 0.0f);
    std::fill(rows_.begin(), rows_.end(), kFloorDb);
    write_ = 0;
    untilRow_ = kFftSize;  // the first row needs a full window
    ready_ = false;
}

void WaterfallAnalyzer::push(const float* mono, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        history_[write_] = mono[i];
        write_ = (write_ + 1) % kFftSize;
        if (--untilRow_ == 0) {
            analyse();
            untilRow_ = hop_;
            ready_ = true;
        }
    }
}

bool WaterfallAnalyzer::rowReady() {
    const bool r = ready_;
    ready_ = false;
    return r;
}

double WaterfallAnalyzer::binOf(double f) { return (kBins - 1) * std::log(f / kFMin) / std::log(kFMax / kFMin); }

void WaterfallAnalyzer::analyse() {
    for (size_t i = 0; i < size_t(kFftSize); ++i) frame_[i] = history_[(write_ + i) % kFftSize] * window_[i];
    fft_.forward(frame_.data(), spectrum_.data());
    for (size_t k = 0; k < power_.size(); ++k) power_[k] = std::norm(spectrum_[k]);

    std::memmove(rows_.data(), rows_.data() + kBins, sizeof(float) * size_t(kRows - 1) * kBins);
    float* row = rows_.data() + size_t(kRows - 1) * kBins;
    const double binHz = fs_ / kFftSize;
    const int last = kFftSize / 2 - 1;
    for (int y = 0; y < kBins; ++y) {
        // Each log bin is the loudest FFT bin it covers, or the interpolated value where it is
        // narrower than one FFT bin (spectrogram() in voice.js).
        const double f = binFreq_[size_t(y)];
        const double lo = (y ? std::sqrt(binFreq_[size_t(y - 1)] * f) : f) / binHz;
        const double hi = (y < kBins - 1 ? std::sqrt(binFreq_[size_t(y + 1)] * f) : f) / binHz;
        double p = 0;
        if (hi - lo < 1.0) {
            const double k = f / binHz;
            const int k0 = std::min(int(k), last);
            const double u = k - k0;
            p = power_[size_t(k0)] * (1.0 - u) + power_[size_t(std::min(last, k0 + 1))] * u;
        } else {
            for (int k = int(lo); k <= int(std::ceil(hi)) && k <= last; ++k) p = std::max(p, double(power_[size_t(k)]));
        }
        const double db = 10.0 * std::log10(p + 1e-12) - refDb_ + kPrintDbOffset;
        row[y] = float(std::max(double(kFloorDb), db));
    }
}

}  // namespace om::dsp
