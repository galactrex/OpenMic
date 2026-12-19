#pragma once
// Gate: soft downward expander. Realtime rules: setParams() and process() never allocate, lock,
// throw or do I/O. prepare() allocates (the detector ring is sized there).
//
// Design values are fixed: detector = 10 ms sliding-window mean power of the channel-linked
// signal (max over channels of x^2); opens at the threshold, closes 4 dB below it once the
// detector has stayed under that for the hold (120 ms counted from the end of the sound: the 10 ms
// detector tail plus a 110 ms counter); 1:2 expansion below the threshold, floored at gateRangeDb.
// Gain reduction glides in dB: 1 ms toward 0 while open, 250 ms in both directions while closed.
// The slow glide while closed makes the expander follow the average room level: room noise is
// pink, its 10 ms reading swings by several dB, and a fast rise would ride those peaks.
//
// All state is linked (one detector, one gain for every channel), so process() handles any channel
// count; maxCh only exists to keep the stage interface uniform.
#include "dsp/params.h"

#include <vector>

namespace om::dsp {

class Gate {
public:
    void prepare(double fs, int maxCh);  // non-RT: sizes the detector ring
    void setParams(const ChainParams&);  // RT-safe
    void process(double* const* ch, int nCh, int n);  // RT. Before the first setParams: passthrough.
    float grDb() const { return static_cast<float>(gr_); }  // current gain reduction, <= 0 dB
    bool isOpen() const { return open_; }
    void reset();  // clears detector, hold and gain state (gate closed, GR 0 dB)

private:
    double fs_ = 48000.0;
    bool primed_ = false;

    double threshDb_ = -52.0, rangeDb_ = -18.0;
    double closeDb_ = -56.0;  // threshold - hysteresis
    double closePowHi_ = 0.0; // mean power surely above closeDb_ (see setParams)

    std::vector<double> ring_;  // linked power of the last 10 ms
    size_t pos_ = 0;
    double sum_ = 0.0;  // running sum of ring_
    double lap_ = 0.0;  // sum of the values written since pos_ last wrapped

    bool open_ = false;
    int hold_ = 0;
    int holdLen_ = 0;
    double attack_ = 0.0, release_ = 0.0;  // one-pole coefficients
    double gr_ = 0.0;                      // smoothed gain reduction, dB
};

}  // namespace om::dsp
