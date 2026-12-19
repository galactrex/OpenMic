#pragma once
// The live voiceprint's analysis: post-chain mono in, rows of a log-frequency spectrogram out,
// matching the concept's spectrogram() in design/concepts/shared/voice.js: a 2048-point Hann
// FFT every 40 ms, 420 log-spaced bins from 30 Hz to 16 kHz, 150 rows (about 6 s).
#include "dsp/fft.h"

#include <complex>
#include <cstddef>
#include <vector>

namespace om::dsp {

class WaterfallAnalyzer {
public:
    static constexpr int kFftSize = 2048;
    static constexpr int kRows = 150;
    static constexpr int kBins = 420;
    static constexpr double kFMin = 30.0, kFMax = 16000.0;
    static constexpr double kHopSec = 0.040;
    static constexpr float kFloorDb = -120.0f;  // rows before the first analysis, and silence
    // Lines the dBFS of a full-scale sine up with the concept's print scale, whose colour map
    // input is v = (db + 62) / 60: pink noise at -18 dBFS RMS gives the fixture's mean v.
    static const float kPrintDbOffset;

    WaterfallAnalyzer();
    // Clears the history. fs > 0.
    void prepare(double fs);
    void push(const float* mono, size_t n);
    // True once per batch of new rows since the last call.
    bool rowReady();
    // kRows x kBins dB values, oldest row first.
    const float* rowsDb() const { return rows_.data(); }
    // The log bin of frequency f, 0 .. kBins - 1, unrounded (the concept's X(f) in bins).
    static double binOf(double f);

private:
    void analyse();

    RealFft fft_;
    std::vector<float> window_, history_, frame_, power_, rows_;
    std::vector<std::complex<float>> spectrum_;
    std::vector<double> binFreq_;
    double fs_ = 48000.0, refDb_ = 0.0;
    size_t write_ = 0;      // next history slot; history_ holds the last kFftSize samples
    size_t untilRow_ = kFftSize, hop_ = 1920;
    bool ready_ = false;
};

}  // namespace om::dsp
