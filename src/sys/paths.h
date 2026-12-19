#pragma once
// Where OpenMic keeps per-mic state. Pure string builders: nothing here touches the file system.
//
// endpointGuid is the endpoint's PKEY_AudioEndpoint_GUID value in its braced text form,
// "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}". It ends up in a file path written by the elevated
// installer, so anything else (a path fragment, a stray character) yields an empty string
// instead of a path.
#include <string>
#include <string_view>

namespace om::sys {

// %ProgramData%\Galactrex\OpenMic, from the ProgramData known folder; empty if that lookup fails.
std::wstring dataDir();
// dataDir()\mics\{GUID}.omic and dataDir()\mics\{GUID}.backup (GUID upper-cased, same rule as
// mappingName; NTFS ignores the case); empty on a bad GUID or no dataDir().
std::wstring micFile(std::wstring_view endpointGuid);
std::wstring backupFile(std::wstring_view endpointGuid);
// The same names under another folder (the test build of the APO keeps its files in the build
// tree); empty on a bad GUID or an empty folder.
std::wstring micFileUnder(std::wstring_view dir, std::wstring_view endpointGuid);
std::wstring backupFileUnder(std::wstring_view dir, std::wstring_view endpointGuid);
// Global\Galactrex.OpenMic.{GUID}, GUID upper-cased because kernel object names are case-sensitive
// and audiodg reports it upper case while MMDevice IDs are lower case. Empty on a bad GUID.
std::wstring mappingName(std::wstring_view endpointGuid);

}  // namespace om::sys
