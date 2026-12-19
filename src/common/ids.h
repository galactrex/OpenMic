#pragma once
// Names shared by the APO and the app. Both sides build paths and object names from these, so a
// typo cannot make them disagree.
#include <guiddef.h>

namespace om::common {

// Under the ProgramData known folder.
inline constexpr wchar_t kDataSubdir[] = L"Galactrex\\OpenMic";
inline constexpr wchar_t kMicsSubdir[] = L"mics";
inline constexpr wchar_t kMicFileExt[] = L".omic";
inline constexpr wchar_t kBackupFileExt[] = L".backup";

// Global\ because the APO runs in audiodg's session-0 service process and the app in the user's
// session; a Local\ name would give each its own private object.
inline constexpr wchar_t kMappingPrefix[] = L"Global\\Galactrex.OpenMic.";

// The installer writes one CLSID into the endpoint's LFX slot and the other into its SFX slot.
// One CLSID in both would run the chain twice; the SFX object passes audio through (or, later,
// hosts the vendor SFX it replaced).
// {7A2352E4-0FF4-43DC-B6E2-29440D4F62A8}
inline constexpr GUID CLSID_OpenMicLfx = {0x7a2352e4, 0x0ff4, 0x43dc, {0xb6, 0xe2, 0x29, 0x44, 0x0d, 0x4f, 0x62, 0xa8}};
// {E9413D91-BDC7-4BC2-8834-0E2BC57BDEF0}
inline constexpr GUID CLSID_OpenMicSfx = {0xe9413d91, 0xbdc7, 0x4bc2, {0x88, 0x34, 0x0e, 0x2b, 0xc5, 0x7b, 0xde, 0xf0}};

}  // namespace om::common
