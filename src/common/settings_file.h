#pragma once
// The per-mic .omic settings file: UTF-8 "key = value" lines.
//
//   - A line whose first non-blank character is '#' is a comment; blank lines are skipped.
//   - "format = 1" must be the first key. Any other format value, or no format key, is rejected.
//   - Unknown keys are ignored, so a newer app's file still loads in an older APO.
//   - Missing keys keep the ChainParams{} / MicMeta{} defaults, so an older file still loads.
//   - Numbers are written shortest-round-trip and parsed locale-free; every value is clamped.
//
// The APO parses this file written by a user-writable process, so fromText treats its input as
// hostile: it never throws, never allocates, never reads outside the view, and on false leaves
// both outputs untouched.
#include "dsp/params.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace om::common {

struct MicMeta {
    wchar_t endpointId[128];  // UTF-16 in memory, UTF-8 in the file; always NUL-terminated
    char voice[32];           // UTF-8 name of the voice the settings came from
};

// Larger input is rejected before parsing; a real file is about 1 KiB.
inline constexpr std::size_t kMaxSettingsBytes = 64 * 1024;

// Writes every setting, bands included, as dsp::clamp() would leave it (so NaN and infinities
// become legal values). ChainParams::version and the reserved bytes are layout fields, not
// settings, and are not written. Strings are sanitised so the output always parses:
// control characters and invalid UTF-8 become '?', unpaired surrogates become U+FFFD, and
// leading/trailing blanks are lost on reading.
std::string toText(const dsp::ChainParams& p, const MicMeta& meta);

// True when the text is a format-1 settings file; out and meta then hold its clamped values.
bool fromText(std::string_view text, dsp::ChainParams& out, MicMeta& meta) noexcept;

}  // namespace om::common
