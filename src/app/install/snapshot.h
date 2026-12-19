#pragma once
// Zero-junk evidence: a snapshot of everything OpenMic could touch on a machine, and a diff of
// two snapshots. Taken before install and after uninstall, an empty diff is the proof that
// nothing of OpenMic is left and every value we did not own is byte-identical.
//
// What a snapshot holds (see defaultScope() for the real list):
// - Registry: each scope key with its values and everything below it. A scope key's own presence
//   is recorded even when it is absent, so a key that appears (even empty) is a difference.
//   Values compare by type and exact bytes.
// - Files: each scope folder's tree, every file by relative path, size and SHA-256. A missing
//   folder is recorded as "absent". Links (reparse points) are recorded by their reparse tag and
//   never followed: a folder link is not walked and a file link is not hashed.
// - Services: the state of each named service.
// Anything that cannot be read is recorded as "<unreadable: code>" (a Win32 error code, or an
// NTSTATUS from BCrypt), never skipped, so a read failure can never pass as "nothing there".
//
// Both snapshots of a comparison must be taken by the same user: the HKCU Run key and %TEMP% are
// the calling user's. An administrator elevating over the shoulder of a standard user is another
// user, with another HKCU and another TEMP folder, and the comparison would then be meaningless.
// Out of scope: Windows' own caches (Prefetch, AmCache, BAM), which record every program run.
#include "app/install/registry.h"

#include <windows.h>

#include <compare>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace om::install {

// The Add/Remove Programs entry, root-relative for an IRegistry rooted at HKLM.
inline constexpr wchar_t kUninstallKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\OpenMic";

enum class Hive : uint8_t { HKLM, HKCU };

struct RegScope {
    Hive hive;
    std::wstring key;  // root-relative, as IRegistry takes it
    // Empty: key is captured with everything below it. Otherwise key's subkeys are enumerated
    // and key\<subkey>\perSubkey is captured for each one instead (every endpoint's FxProperties,
    // whatever the endpoint's state).
    std::wstring perSubkey;
};

struct FileScope {
    std::wstring label;  // how the folder is shown and stored, e.g. "%ProgramData%\Galactrex"
    std::wstring dir;    // the real folder; empty when it could not be located
    // Empty: the whole tree under dir. Otherwise only dir's entries whose name starts with this
    // (case-insensitive), with everything below them.
    std::wstring prefix;
};

enum class ServiceState : uint8_t {
    NotInstalled,
    Stopped,
    StartPending,
    StopPending,
    Running,
    ContinuePending,
    PausePending,
    Paused,
};

// nullopt when the state cannot be read; GetLastError() then says why.
using ServiceQuery = std::function<std::optional<ServiceState>(std::wstring_view name)>;

struct SnapshotScope {
    std::vector<RegScope> registry;
    std::vector<FileScope> files;
    std::vector<std::wstring> services;
    ServiceQuery queryService;
};

// The real scope: every capture endpoint's FxProperties, both CLSIDs' CLSID and
// AudioProcessingObjects keys, the Uninstall entry, HKLM and HKCU Run, %ProgramData%\Galactrex,
// %ProgramFiles%\Galactrex, %ProgramFiles%\OpenMic* (the uninstall helper), %TEMP%\OpenMic*, and
// the audiosrv and AudioEndpointBuilder services queried read-only through the service control
// manager.
SnapshotScope defaultScope();

enum class EntryKind : uint8_t { Key, Value, FolderRoot, Folder, File, Service };

struct Location {
    EntryKind kind;
    // Key, Value: "HKLM\<key>" or "HKCU\<key>". FolderRoot, Folder, File: the scope's label.
    // Service: the service name.
    std::wstring where;
    // Value: the value name (L"" is the default value). Folder, File: the path relative to the
    // scope's folder. FolderRoot: the scope's prefix followed by '*', or L"". Otherwise L"".
    std::wstring name;
    auto operator<=>(const Location&) const = default;
};

struct Snapshot {
    // Location -> state in a canonical text form:
    //   Key, FolderRoot: "present" or "absent" (FolderRoot also "not a folder");
    //   Value: "<type> <hex bytes>"; Folder: "present"; File: "<size> <sha-256 hex>";
    //   Folder or File that is a reparse point: "link 0x<tag>"; Service: the state's name;
    //   anything that could not be read: "<unreadable: <code>>".
    std::map<Location, std::wstring> entries;
    bool operator==(const Snapshot&) const = default;
};

// Reads only: nothing is created, changed or deleted anywhere.
Snapshot take(IRegistry& hklm, IRegistry& hkcu, const SnapshotScope& scope);

// One human-readable line per difference, in location order:
//   "+ added <what>: <state>", "- removed <what>: <state>", "~ changed <what>: <before> -> <after>".
// Empty when the snapshots are identical.
std::vector<std::wstring> diff(const Snapshot& before, const Snapshot& after);

// What either snapshot did not see, one line per location and state, in location order:
//   "! unreadable <what>: <state>". Lists every "<unreadable: …>" entry and every scope folder or
// folder recorded as a link (never walked). Equal failures in both snapshots are not evidence
// that nothing changed there, so diff() alone can never prove a scope clean.
std::vector<std::wstring> unseen(const Snapshot& before, const Snapshot& after);

// diff() split by owner, for the zero-junk report: `ours` are differences in what OpenMic makes
// (its CLSID and APO keys, its Apps & Features entry, its Run value, its folders under Galactrex,
// the uninstall helper, its shortcuts, Windows Audio's services, and any FxProperties value whose
// bytes before or after hold an OpenMic CLSID); `others` is everything else (a mic plugged in
// since, a driver's own values, another Galactrex product). Only `ours` means OpenMic left junk.
struct JunkReport {
    std::vector<std::wstring> ours, others;
};
JunkReport junkReport(const Snapshot& before, const Snapshot& after);

// A versioned, line-based UTF-8 text file. save() returns false (with GetLastError()) when the
// file cannot be written. load() never throws; nullopt for a missing, unreadable, truncated or
// malformed file.
bool save(const Snapshot& snapshot, const std::wstring& file);
std::optional<Snapshot> load(const std::wstring& file);
// The same file format as bytes, for callers that write or read through a handle they checked
// themselves. encode() is nullopt only when memory runs out; decode() never throws.
std::optional<std::string> encode(const Snapshot& snapshot);
std::optional<Snapshot> decode(std::string_view bytes);

// The command line, for OpenMic.exe:
//   --snapshot <file>           takes a snapshot of this machine, saves it and prints how many
//                               entries could not be read
//   --junkdiff <before> <after> prints every difference, then every unseen() line, a summary and
//                               the out-of-scope sentence
// Exit codes (Tasks 16 and 18 act on them):
//   0  --snapshot: saved. --junkdiff: identical, and both snapshots saw their whole scope.
//   1  --junkdiff: differences found (wins over 3).
//   2  usage error, or a file that could not be written, read or parsed.
//   3  --junkdiff: no differences seen, but part of the scope was not read; not a clean result.
// argv[0] is the program. Output goes to the console, or as UTF-8 to a redirected stdout.
int runSnapshotCli(int argc, wchar_t** argv);
// The same with the machine and the output injected; out gets one line per call, without a
// line break.
int runSnapshotCli(int argc, wchar_t** argv, IRegistry& hklm, IRegistry& hkcu, const SnapshotScope& scope,
                   const std::function<void(std::wstring_view line)>& out);

}  // namespace om::install
