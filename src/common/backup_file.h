#pragma once
// The per-mic .backup file: every FxProperties value OpenMic changed on one endpoint, as it was
// before. The installer writes it (Task 17) before touching FxProperties and restores from it on
// uninstall; the APO reads it in Initialize to find the vendor LFX/SFX it replaced and must chain.
//
// UTF-8 "key = value" lines, in the style of the settings file but strict, because uninstall
// restores registry values byte for byte from it:
//
//   # comment
//   format = 1
//   endpoint = {BBC8631A-AAFC-4C1D-9BFF-F5A4D48A6095}
//   fxproperties = absent
//   {d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1 = 1 7B0031004100...0000
//   {d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5 = absent
//
//   - "format = 1" must be the first key, and "endpoint" (the braced endpoint GUID) appear once.
//   - "fxproperties = absent" is optional and appears at most once, with no other value: the
//     endpoint had no FxProperties key until OpenMic created it.
//   - Every other key is a value name, "{fmtid},pid" with a braced GUID and a canonical decimal
//     pid; it appears at most once (names compare case-insensitively, as in the registry).
//   - A value is "absent" (it did not exist, so restoring means deleting it) or "<type> <hex>":
//     the REG_* type in canonical decimal, one space, then the data bytes as hex, two digits per
//     byte. Empty data is the type alone.
//   - Unknown keys, a malformed line or anything over the caps below is a refusal of the whole
//     file, never a partial result. '#' comments, blank lines, CRLF and a UTF-8 BOM are allowed.
//
// The file sits in a folder the signed-in user can write, so the parser treats it as hostile.
#include <guiddef.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace om::common {

inline constexpr std::size_t kMaxBackupBytes = 64 * 1024;
inline constexpr std::size_t kMaxBackupValues = 16;
// FxProperties CLSID strings are 78 bytes; the cap leaves room for multi-string mode lists.
inline constexpr std::size_t kMaxBackupValueBytes = 4096;

// winnt.h's REG_SZ, without pulling windows.h into this portable library.
inline constexpr uint32_t kRegSz = 1;

// PKEY_FX_PreMixEffectClsid (the LFX slot) and PKEY_FX_StreamEffectClsid (the SFX slot) from
// audioenginebaseapo.h, spelled as FxProperties names its values.
inline constexpr wchar_t kFxLfxValueName[] = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1";
inline constexpr wchar_t kFxSfxValueName[] = L"{d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5";

struct BackupValue {
    std::wstring name;           // "{fmtid},pid"
    bool present = false;        // false: the value did not exist before OpenMic wrote it
    uint32_t type = 0;           // REG_* type; 0 when absent
    std::vector<uint8_t> data;   // exact bytes as stored; empty when absent
    bool operator==(const BackupValue&) const = default;
};

struct Backup {
    std::wstring endpointGuid;  // braced, as written
    // OpenMic created the endpoint's FxProperties key (Windows 10 often has none), so taking
    // OpenMic off deletes the key again when nothing else has been put in it.
    bool fxKeyAbsent = false;
    std::vector<BackupValue> values;
};

// False (and out untouched) when the backup is something backupFromText would refuse, so a file
// the installer writes always reads back.
bool backupToText(const Backup& b, std::string& out);

// True when text is a valid format-1 backup; out then holds it. On false, out is untouched.
bool backupFromText(std::string_view text, Backup& out) noexcept;

// The original CLSID in the LFX / SFX slot, when the backup records one as a REG_SZ braced GUID
// (trailing NULs ignored, any case). Absent, another type, GUID_NULL, anything else, and either
// of OpenMic's own CLSIDs all give nullopt: there is nothing to chain, and chaining ourselves
// would recurse.
std::optional<GUID> originalLfx(const Backup& b);
std::optional<GUID> originalSfx(const Backup& b);

}  // namespace om::common
