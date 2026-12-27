#pragma once
// What a release says about itself, and the proof that Galactrex said it. Every release carries
// openmic-update.txt, written by tools/sign-update.mjs, LF line ends, nothing before or after:
//   openmic-update 1
//   version 1.0.2
//   size <bytes of OpenMic.exe>
//   sha256 <OpenMic.exe, 64 hex digits>
//   filter <SHA-256 of the OpenMicApo.dll inside it>
//   signature <ECDSA P-256 over the SHA-256 of every line above, r then s, 128 hex digits>
// The app later runs that exe with administrator rights, so nothing in the text is used before the
// signature holds, and a download is OpenMic only when its size and hash are the signed ones.
#include <array>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

namespace om::update {

using Hash = std::array<std::uint8_t, 32>;
using PublicKey = std::array<std::uint8_t, 64>;  // the P-256 point, X then Y

inline constexpr std::size_t kMaxTextBytes = 1024;
inline constexpr std::uint32_t kMaxExeBytes = 64u * 1024 * 1024;

struct Version {
    unsigned major = 0, minor = 0, patch = 0;
    auto operator<=>(const Version&) const = default;
};
// "1.0.2": three numbers of at most five digits, no leading zeros, nothing else.
bool parseVersion(std::string_view text, Version& out);
std::string versionText(const Version&);

struct Release {
    Version version;
    std::uint32_t size = 0;
    Hash exe{}, filter{};
};

// False, and out unchanged, unless the text has exactly the form above and key signed it.
bool readRelease(std::string_view text, const PublicKey& key, Release& out);

bool sha256(std::span<const std::uint8_t> bytes, Hash& out);
// The bytes are the OpenMic.exe the release names.
bool isExeOf(const Release&, std::span<const std::uint8_t> bytes);

// A build whose key.h was never filled in: it does not look for updates.
bool hasKey(const PublicKey&);

// The update lines of the prefs file: updates=0 switches the check off, checked= is when OpenMic was
// last found up to date (Unix seconds). Missing or odd lines read as on and never.
struct Prefs {
    bool on = true;
    std::int64_t checked = 0;
};
Prefs readPrefs(std::string_view text);
std::string prefsText(const Prefs&);
// On, and a day or more since the last check (or that time lies in the future).
bool checkDue(const Prefs&, std::int64_t now);

}  // namespace om::update
