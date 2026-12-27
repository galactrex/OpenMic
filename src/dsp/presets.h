#pragma once
#include "dsp/params.h"

namespace om::dsp {

enum class Voice { Broadcast, PodcastWarm, SingerAir, GamingClear, Flat, Everyday, Rap, LateNight };

ChainParams preset(Voice);
const char* voiceName(Voice);
// True when p matches the voice within a small float tolerance (labels exactly).
// Drives the "edited" tag in the UI.
bool sameAsPreset(const ChainParams& p, Voice v);
// The same comparison between any two settings (sameAsPreset(p, v) == sameSettings(p, preset(v))).
bool sameSettings(const ChainParams& p, const ChainParams& q);

}  // namespace om::dsp
