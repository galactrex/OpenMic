#pragma once
// Auto: settings for one voice on one mic, worked out from a few seconds of raw speech. Pure
// computation (no Windows, no files), run on a worker thread; the caller owns the recording.
#include "dsp/params.h"

#include <cstdint>
#include <span>

namespace om::tune {

enum class Verdict : std::uint8_t {
    Good,
    Noisy,     // tuned, but the room is loud: less brightness was added than the voice wanted
    Quiet,     // tuned, but even full output gain leaves the voice low: the mic itself needs more gain
    NoVoice,   // less than kMinSpeechSec of speech was heard; nothing was changed
    TooQuiet,  // speech is buried near the floor of the recording; nothing was changed
    Clipping,  // the mic overloads; nothing was changed
};
inline bool tuned(Verdict v) { return v <= Verdict::Quiet; }

struct Result {
    Verdict verdict = Verdict::NoVoice;
    dsp::ChainParams params;  // the settings to use; `style` unchanged when !tuned(verdict)
    // What was measured, in dB. Loudness is LUFS-style (K-weighted, gated).
    float speechDb = -120, noiseDb = -120, loudnessBefore = -120, loudnessAfter = -120;
};

inline constexpr float kMinSpeechSec = 3.0f;
inline constexpr float kTargetLoudness = -18.0f;

// mono: raw mic samples, 16 to 192 kHz, at most a minute is used. style: the voice to fit to this
// person; its EQ is kept as an offset from an even voice.
Result tune(std::span<const float> mono, double fs, const dsp::ChainParams& style);

// The level of an average close voice in the one-third octave around fHz, in dB; only differences
// between frequencies mean anything.
double evenVoiceDb(double fHz);

// Gated, K-weighted loudness of a mono signal (after ITU-R BS.1770).
double loudness(std::span<const float> mono, double fs);

}  // namespace om::tune
