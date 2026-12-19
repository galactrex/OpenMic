#pragma once
#include <cstdint>
#include <type_traits>

namespace om::dsp {

enum class BandType : uint8_t { Off, Bell, LowShelf, HighShelf, LowCut, HighCut };

struct BandParams {
    BandType type;
    uint8_t reserved[3]{};
    float freqHz, gainDb, q;
    char label[16];
};

struct ChainParams {
    uint32_t version = 1;
    bool enabled = true;  // the saved power state
    uint8_t reserved0[3]{};
    float rumbleHz = 80;
    uint8_t rumbleSlope = 24;  // 12 or 24 dB/oct
    uint8_t reserved1[3]{};
    float gateThreshDb = -52, gateRangeDb = -18;  // range <= 0
    BandParams bands[8];
    float essFreqHz = 6500, essThreshDb = -30;
    float compThreshDb = -22, compRatio = 3, compAttackMs = 8, compReleaseMs = 120;
    float limCeilingDb = -1.0f;
    float outGainDb = 2.0f;
};

// Both structs sit in the shared-memory block (src/common/shared_block.h), copied byte for byte
// between the app and the APO. Each size equals the sum of its fields, so there is no implicit
// padding: every byte is a named, zero-initialised field and memcmp of two equal values is 0.
static_assert(std::is_trivially_copyable_v<BandParams>);
static_assert(std::is_trivially_copyable_v<ChainParams>);
static_assert(sizeof(BandParams) == sizeof(BandParams::type) + sizeof(BandParams::reserved) +
                                        3 * sizeof(float) + sizeof(BandParams::label));
static_assert(sizeof(BandParams) == 32);
static_assert(sizeof(ChainParams) ==
              sizeof(ChainParams::version) + sizeof(ChainParams::enabled) + sizeof(ChainParams::reserved0) +
                  sizeof(ChainParams::rumbleHz) + sizeof(ChainParams::rumbleSlope) +
                  sizeof(ChainParams::reserved1) + 2 * sizeof(float) + sizeof(ChainParams::bands) +
                  8 * sizeof(float));
static_assert(sizeof(ChainParams) == 312);

// Pins every field into its legal range. NaN falls back to the field's low bound
// (or to the nearest legal slope); labels are force-terminated.
ChainParams clamp(const ChainParams&);

}  // namespace om::dsp
