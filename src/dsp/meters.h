#pragma once
// Meter taps the chain writes after every block. Plain floats so the struct can sit in the
// shared-memory block the app reads (src/common/shared_block.h).
//
// Levels are dBFS. Gain reductions are dB, <= 0.
namespace om::dsp {

struct MeterTaps {
    float inPeakDb, inRmsDb, outPeakDb, outRmsDb, gateGrDb, essGrDb, compGrDb, limGrDb;
};

}  // namespace om::dsp
