#pragma once
// The bottom row: one picture per stage of what that stage does to the voice (the rumble slope, the
// voice against the gate line, the de-esser's dip, the compressor's curve, peaks under the ceiling,
// the output fader), each over its name, its value and a small line about right now. The settings
// move the pictures; the gate and limiter pictures also run with the live level.
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "dsp/params.h"

#include <array>
#include <string>
#include <vector>

namespace om::ui {

// What the row shows beyond the settings.
struct ChainReadout {
    // False while no audio comes from the mic's filter: the stages show that they are waiting
    // instead of numbers that mean nothing yet.
    bool hearing = true;
    float gateNowDb = 0, compressorNowDb = 0;  // gain reduction now (<= 0)
    // The deepest reduction of the last seconds (<= 0): an "s" is over before a number of it can be read.
    float deesserDeepDb = 0, limiterDeepDb = 0;
    float outPeakDb = 0;  // output peak, dBFS
    // The level going in (RMS) and the peaks coming out, dBFS, one point per LevelHistory step,
    // oldest first; the last point is still filling, levelPhase (0..1) of the way through its step.
    std::vector<float> inLevels, outPeaks;
    float levelPhase = 0;
};

// Output peaks at or below this are silence: the subs say so instead of showing the floor.
inline constexpr float kSilentDbfs = -90.f;

// The small line under each stage's name and value, in stage order.
std::array<std::wstring, 6> chainSubs(const dsp::ChainParams&, const ChainReadout&);

// hotStage: the stage under the pointer (or being dragged): its name brightens; -1 = none.
void drawChainRow(Gfx&, const Layout&, const dsp::ChainParams&, const ChainReadout&, double fs, int hotStage = -1);

}  // namespace om::ui
