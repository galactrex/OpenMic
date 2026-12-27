#include "dsp/presets.h"

#include <cmath>
#include <cstring>

namespace om::dsp {

namespace {

// All voice values live in this one table, so tuning by ear is a one-file change.
// Broadcast mirrors SETTINGS in design/concepts/shared/voice.js; Flat is the identity.
// Bands 7 and 8 stay Off unless a voice deliberately uses a low/high cut (owner decision D5).
struct BandRow {
    BandType type;
    float freqHz, gainDb, q;
    const char* label;
};

struct VoiceRow {
    const char* name;
    float rumbleHz;
    uint8_t rumbleSlope;
    float gateThreshDb, gateRangeDb;
    BandRow bands[8];
    float essFreqHz, essThreshDb;
    float compThreshDb, compRatio, compAttackMs, compReleaseMs;
    float limCeilingDb;
    float outGainDb;
};

constexpr BandRow kLowCut = {BandType::Off, 60.0f, 0.0f, 0.7f, "Low cut"};
constexpr BandRow kHighCut = {BandType::Off, 16000.0f, 0.0f, 0.7f, "High cut"};

// Order must match enum Voice.
constexpr VoiceRow kVoices[] = {
    // Broadcast: tight, present, controlled.
    {"Broadcast", 80, 24, -52, -18,
     {{BandType::LowShelf, 120, 2.0f, 0.7f, "Body"},
      {BandType::Bell, 240, -2.5f, 1.2f, "Mud"},
      {BandType::Bell, 1100, -1.0f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 2.5f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -1.5f, 2.0f, "Edge"},
      {BandType::HighShelf, 10000, 3.0f, 0.7f, "Air"},
      kLowCut, kHighCut},
     6500, -30, -22, 3.0f, 8, 120, -1.0f, 2.0f},

    // Podcast warm: fuller lows, softer highs, gentler compression.
    {"Podcast warm", 70, 24, -54, -16,
     {{BandType::LowShelf, 120, 3.5f, 0.7f, "Body"},
      {BandType::Bell, 240, -1.5f, 1.2f, "Mud"},
      {BandType::Bell, 1100, -0.5f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 1.5f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -2.5f, 2.0f, "Edge"},
      {BandType::HighShelf, 10000, 0.5f, 0.7f, "Air"},
      kLowCut, kHighCut},
     6500, -28, -22, 2.2f, 12, 180, -1.0f, 2.0f},

    // Singer air: more air and presence, lighter gate, lower ratio.
    {"Singer air", 60, 12, -58, -10,
     {{BandType::LowShelf, 120, 1.0f, 0.7f, "Body"},
      {BandType::Bell, 240, -2.0f, 1.2f, "Mud"},
      {BandType::Bell, 1100, -0.5f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 3.5f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -1.0f, 2.0f, "Edge"},
      {BandType::HighShelf, 12000, 5.0f, 0.7f, "Air"},
      kLowCut, kHighCut},
     7500, -28, -20, 2.0f, 15, 200, -1.0f, 1.0f},

    // Gaming clear: stronger rumble cut, firmer gate, presence lift for intelligibility.
    {"Gaming clear", 120, 24, -46, -30,
     {{BandType::LowShelf, 120, -2.0f, 0.7f, "Body"},
      {BandType::Bell, 240, -3.0f, 1.2f, "Mud"},
      {BandType::Bell, 1100, -1.0f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 3.5f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -1.5f, 2.0f, "Edge"},
      {BandType::HighShelf, 10000, 1.5f, 0.7f, "Air"},
      kLowCut, kHighCut},
     6500, -30, -24, 4.0f, 6, 100, -1.0f, 2.0f},

    // Flat: identity settings and the starting point for a new mic. The six bands are present at
    // 0 dB so there is something to drag (the EQ skips a settled 0 dB band: the sound is untouched);
    // gate/comp/ess/limiter out of the way, unity output.
    {"Flat", 20, 12, -52, 0,
     {{BandType::LowShelf, 120, 0.0f, 0.7f, "Body"},
      {BandType::Bell, 240, 0.0f, 1.0f, "Mud"},
      {BandType::Bell, 1100, 0.0f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 0.0f, 1.0f, "Presence"},
      {BandType::Bell, 6800, 0.0f, 1.0f, "Edge"},
      {BandType::HighShelf, 10000, 0.0f, 0.7f, "Air"},
      kLowCut, kHighCut},
     6500, 0, 0, 1.0f, 8, 120, 0.0f, 0.0f},

    // Everyday: calls and chats, cleaned up without sounding processed.
    {"Everyday", 80, 24, -54, -12,
     {{BandType::LowShelf, 120, 0.5f, 0.7f, "Body"},
      {BandType::Bell, 240, -2.0f, 1.2f, "Mud"},
      {BandType::Bell, 1100, -0.5f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 2.0f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -1.0f, 2.0f, "Edge"},
      {BandType::HighShelf, 10000, 1.5f, 0.7f, "Air"},
      kLowCut, kHighCut},
     6500, -30, -22, 2.5f, 10, 150, -1.0f, 2.0f},

    // Rap: up front and even, with a fast compressor that keeps up with fast words.
    {"Rap", 80, 24, -50, -14,
     {{BandType::LowShelf, 120, 1.0f, 0.7f, "Body"},
      {BandType::Bell, 240, -3.0f, 1.2f, "Mud"},
      {BandType::Bell, 1100, -1.5f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 3.5f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -2.0f, 2.0f, "Edge"},
      {BandType::HighShelf, 11000, 3.0f, 0.7f, "Air"},
      kLowCut, kHighCut},
     7000, -32, -26, 4.5f, 4, 80, -1.0f, 3.0f},

    // Late night: low and close with a soft top. Speaking softly is lifted, and the gate stays low.
    {"Late night", 60, 24, -60, -10,
     {{BandType::LowShelf, 120, 3.0f, 0.7f, "Body"},
      {BandType::Bell, 240, -2.0f, 1.2f, "Mud"},
      {BandType::Bell, 1100, 0.0f, 1.0f, "Honk"},
      {BandType::Bell, 3200, 1.0f, 0.9f, "Presence"},
      {BandType::Bell, 6800, -3.0f, 2.0f, "Edge"},
      {BandType::HighShelf, 10000, -1.0f, 0.7f, "Air"},
      kLowCut, kHighCut},
     6000, -34, -30, 3.5f, 10, 220, -1.0f, 4.0f},
};

constexpr int kVoiceCount = static_cast<int>(sizeof(kVoices) / sizeof(kVoices[0]));

const VoiceRow& row(Voice v) {
    int i = static_cast<int>(v);
    if (i < 0 || i >= kVoiceCount) i = 0;
    return kVoices[i];
}

void copyLabel(char (&dst)[16], const char* src) {
    std::memset(dst, 0, sizeof(dst));
    for (size_t i = 0; i + 1 < sizeof(dst) && src[i]; ++i) dst[i] = src[i];
}

bool near(float a, float b) { return std::fabs(a - b) <= 1e-4f; }

}  // namespace

ChainParams preset(Voice v) {
    const VoiceRow& r = row(v);
    ChainParams p{};  // zero-fills bands, labels included
    p.rumbleHz = r.rumbleHz;
    p.rumbleSlope = r.rumbleSlope;
    p.gateThreshDb = r.gateThreshDb;
    p.gateRangeDb = r.gateRangeDb;
    for (int i = 0; i < 8; ++i) {
        const BandRow& b = r.bands[i];
        p.bands[i].type = b.type;
        p.bands[i].freqHz = b.freqHz;
        p.bands[i].gainDb = b.gainDb;
        p.bands[i].q = b.q;
        copyLabel(p.bands[i].label, b.label);
    }
    p.essFreqHz = r.essFreqHz;
    p.essThreshDb = r.essThreshDb;
    p.compThreshDb = r.compThreshDb;
    p.compRatio = r.compRatio;
    p.compAttackMs = r.compAttackMs;
    p.compReleaseMs = r.compReleaseMs;
    p.limCeilingDb = r.limCeilingDb;
    p.outGainDb = r.outGainDb;
    return p;
}

const char* voiceName(Voice v) { return row(v).name; }

bool sameAsPreset(const ChainParams& p, Voice v) { return sameSettings(p, preset(v)); }

bool sameSettings(const ChainParams& p, const ChainParams& q) {
    if (p.version != q.version || p.enabled != q.enabled || p.rumbleSlope != q.rumbleSlope) return false;
    if (!near(p.rumbleHz, q.rumbleHz) || !near(p.gateThreshDb, q.gateThreshDb) ||
        !near(p.gateRangeDb, q.gateRangeDb))
        return false;
    for (int i = 0; i < 8; ++i) {
        const BandParams& a = p.bands[i];
        const BandParams& b = q.bands[i];
        if (a.type != b.type || !near(a.freqHz, b.freqHz) || !near(a.gainDb, b.gainDb) || !near(a.q, b.q) ||
            std::strncmp(a.label, b.label, sizeof(a.label)) != 0)
            return false;
    }
    return near(p.essFreqHz, q.essFreqHz) && near(p.essThreshDb, q.essThreshDb) &&
           near(p.compThreshDb, q.compThreshDb) && near(p.compRatio, q.compRatio) &&
           near(p.compAttackMs, q.compAttackMs) && near(p.compReleaseMs, q.compReleaseMs) &&
           near(p.limCeilingDb, q.limCeilingDb) && near(p.outGainDb, q.outGainDb);
}

}  // namespace om::dsp
