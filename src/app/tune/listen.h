#pragma once
// Auto's ears: follows someone reading one sentence out loud, knows how far they probably are and
// when they have finished, and makes the before and after clips. Pure computation; the samples
// stay in memory and go with these objects.
#include "app/tune/tune.h"

#include <span>
#include <vector>

namespace om::tune {

class Listener {
public:
    static constexpr double kBlockSec = 0.02;   // one level reading
    static constexpr double kBarSec = 0.065;    // one bar of the waveform
    static constexpr double kReadSec = 7.0;     // the sentence at an ordinary pace
    static constexpr double kPauseSec = 1.0;    // a pause this long after most of it: finished
    static constexpr double kNothingSec = 12.0, kMaxSec = 20.0;

    enum class State { Listening, Heard, Nothing };

    void start(double fs, int channels);
    bool started() const { return fs_ > 0; }
    void push(std::span<const float> interleaved);

    State state() const { return state_; }
    double seconds() const { return fs_ > 0 ? double(frames_) / fs_ : 0.0; }
    double talking() const { return talking_; }  // seconds, the short gaps between words included
    float progress() const { return progress_; }  // 0..1 through the sentence, never backwards
    const std::vector<float>& bars() const { return bars_; }  // peaks, 0..1
    double fs() const { return fs_; }
    // The channel the voice is on: an interface often has the mic on one side of a stereo pair.
    std::vector<float> voice() const;

private:
    void judge();
    size_t loudest() const;

    double fs_ = 0;
    size_t frames_ = 0, blockFrames_ = 0, inBlock_ = 0, barFrames_ = 0, inBar_ = 0;
    std::vector<std::vector<float>> ch_, levels_;  // per channel: samples, dB per block
    std::vector<double> sum_;
    float barPeak_ = 0;
    std::vector<float> bars_;
    double talking_ = 0;
    float progress_ = 0;
    State state_ = State::Listening;
};

// What Auto made of a recording. before and after are the same words, equally long.
struct Take {
    Result result;
    double fs = 0;
    std::vector<float> before, after;
};
Take makeTake(std::span<const float> mono, double fs, const dsp::ChainParams& style);

// The loudest sample of each of n equal parts, 0..1.
std::vector<float> peaks(std::span<const float> mono, size_t n);

}  // namespace om::tune
