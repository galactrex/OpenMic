#pragma once
// The chain row of concept B: six stages (rumble cut, gate, de-esser, compressor, limiter,
// output) under a 1 px rule, each with its title, value, detail line and, for the dynamics
// stages, the last 10 s of gain reduction fading out to the left with a dot at "now".
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "dsp/params.h"

#include <array>
#include <string>
#include <vector>

namespace om::ui {

// What the chain row shows beyond the settings: live gain reduction and output peak.
struct ChainReadout {
    // False while no audio comes from the mic's filter: the stages show that they are waiting
    // instead of numbers that mean nothing yet.
    bool hearing = true;
    float deesserNowDb = 0, compressorNowDb = 0, limiterNowDb = 0;  // gain reduction now (<= 0)
    float outPeakDb = 0;                                            // output peak, dBFS
    // Gain-reduction history, oldest first, as positive dB of reduction: gate, de-esser,
    // compressor, limiter. An empty history draws no trace.
    std::array<std::vector<float>, 4> traces;
};

// Output peaks at or below this are silence: the subs say so instead of showing the floor.
inline constexpr float kSilentDbfs = -90.f;

// The small line under each stage's value, in stage order.
std::array<std::wstring, 6> chainSubs(const dsp::ChainParams&, const ChainReadout&);

// hotStage: the stage under the pointer (or being dragged): its title brightens; -1 = none.
void drawChainRow(Gfx&, const Layout&, const dsp::ChainParams&, const ChainReadout&, int hotStage = -1);

}  // namespace om::ui
