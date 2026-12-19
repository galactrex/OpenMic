#pragma once
// Installing OpenMic: the app and the filter DLL into Program Files, the COM and APO registration
// of both CLSIDs, the data folder with its ACL, the "before install" snapshot, and the
// Apps & Features entry; and adding or removing a mic (bottom of this file). Run by
// OpenMic.exe --elevated install | add-mic | remove-mic; everything machine-specific comes
// in through the parameters, so tests run it on the fake registry and folders under the build
// directory.
//
// What one install writes (root-relative keys, an IRegistry rooted at HKLM; REG_SZ with its NUL):
//   SOFTWARE\Classes\CLSID\{id}                        (default) = role name
//   SOFTWARE\Classes\CLSID\{id}\InprocServer32         (default) = <programDir>\OpenMicApo.dll,
//                                                      ThreadingModel = "Both"
//   SOFTWARE\Classes\AudioEngine\AudioProcessingObjects\{id}
//       FriendlyName = role name, Copyright = "Galactrex", APOInterface0 = IID_IAudioProcessingObject,
//       DWORDs MajorVersion 1, MinorVersion 0, Flags 0xF, Min/MaxInputConnections 1,
//       Min/MaxOutputConnections 1, MaxInstances 0xFFFFFFFF, NumAPOInterfaces 1
//   for both CLSIDs (roles "OpenMic voice chain" for LFX, "OpenMic system effects" for SFX), and
//   kUninstallKey: DisplayName, Publisher, UninstallString, EstimatedSize, NoModify 1, NoRepair 1.
// Files: <programDir>\..\ and <programDir> (kProgramDirSddl), <programDir>\OpenMic.exe and
// OpenMicApo.dll (kProgramFileSddl) and install.snap (kInstallSnapshotSddl); the data folder
// levels <dataDir>\.. (sys::kVendorDirSddl), <dataDir> and <dataDir>\mics (sys::kDataDirSddl).
//
// Everything install and uninstallCore do in Program Files and ProgramData goes through handles:
// the top (Program Files, ProgramData) is opened by path and must be a real folder; each level
// and file below is opened or created relative to its already checked parent, never following a
// junction or symlink, and the levels are held open without delete sharing so none can be renamed
// or swapped for a link while the run lasts. Everything this run creates gets its descriptor at
// creation, owner included: Administrators (O:BA), whatever the token's default owner. A level
// or file this run did not create is never re-ACLed. Before anything changes, each existing level
// must be a real folder whose owner is Administrators or SYSTEM (or, under Program Files,
// TrustedInstaller) and whose DACL lets nobody else change it beyond what that level's own
// descriptor grants: nothing for both Galactrex folders and the program folder; for OpenMic and
// mics under ProgramData, kDataDirSddl's signed-in-users modify, to the folder and to what is
// made in it later (inheritable ACEs count). An existing OpenMic.exe or OpenMicApo.dll must be a
// plain file passing the same owner check that only administrators may change. Otherwise
// install refuses with ExitCode::UnsafeFolder.
#include "app/install/endpoints.h"
#include "app/install/registry.h"
#include "app/install/services.h"
#include "app/install/snapshot.h"

#include <windows.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace om::install {

// Every exit code OpenMic.exe returns. The snapshot modes keep runSnapshotCli's codes.
// OpenMic.exe is a GUI program: cmd.exe does not wait for it, so a script that reads
// %ERRORLEVEL% runs it as `start /wait OpenMic.exe ...` (PowerShell waits when its output is
// piped or with Start-Process -Wait).
enum class ExitCode : int {
    Ok = 0,
    SnapshotDifferences = 1,     // --junkdiff: differences found
    Usage = 2,                   // bad command line, or a file the snapshot modes cannot read or write
    UiNotReady = 2,              // retired (builds before the window); kept so no code changes meaning
    SnapshotIncomplete = 3,      // --junkdiff: no differences seen, but part of the scope was unreadable
    RenderFailed = 4,            // --render-still: bad fixture, or drawing or writing the PNG failed;
                                 // no arguments: the window got no graphics device
    NotElevated = 5,             // --elevated ...: started without administrator rights; nothing changed
    InstallFailed = 6,           // install failed and every change it made was undone
    InstallFailedDirty = 7,      // install failed and some change could not be undone (see the output)
    AudioNotRestarted = 8,       // installed (the new DLL is in place), but Windows Audio did not start again
    NoEmbeddedDll = 9,           // this OpenMic.exe carries no OpenMicApo.dll resource; nothing changed
    UnsafeFolder = 10,           // an existing folder level (or installed exe or DLL) is a link, a file,
                                 // foreign-owned or changeable by non-administrators; nothing changed
    InstallFailedAudioDown = 11, // install failed and was undone, but Windows Audio did not start again
    ExeNotVerified = 12,         // the exe on disk could not be proven to be the running one; nothing changed
    MicNotFound = 13,            // add-mic / remove-mic: no active capture endpoint has that GUID; nothing changed
    MicFailed = 14,              // add-mic / remove-mic failed and every change it made was undone
    MicFailedDirty = 15,         // add-mic / remove-mic failed and some change could not be undone
    MicFailedAudioDown = 16,     // add-mic / remove-mic failed and Windows Audio did not start again
    UninstallFailed = 17,        // uninstall: a mic could not be put back, so nothing was removed
    UninstallIncomplete = 18,    // uninstall: OpenMic was removed, but something was left (see the output)
    Cancelled = 19,              // the administrator prompt was declined; nothing changed
    AppRunning = 20,             // --elevated install, --uninstall: the open OpenMic window did not close; nothing changed
};

inline constexpr wchar_t kExeName[] = L"OpenMic.exe";
inline constexpr wchar_t kDllName[] = L"OpenMicApo.dll";
inline constexpr wchar_t kInstallSnapshotName[] = L"install.snap";
inline constexpr wchar_t kDisplayName[] = L"OpenMic by Galactrex";
inline constexpr wchar_t kPublisher[] = L"Galactrex";
// install.snap: owned by Administrators; SYSTEM, Administrators and the owner only. Protected, so
// nothing inherited can open it to anyone else. OWNER RIGHTS is Administrators in production; it
// lets an unelevated test (withoutAdminOwner) read back what it wrote.
inline constexpr wchar_t kInstallSnapshotSddl[] = L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)";
// The program folder and its Galactrex parent: owned by Administrators; SYSTEM and Administrators
// full control; read and execute for Users (which includes LOCAL SERVICE, audiodg's account),
// ALL APPLICATION PACKAGES and ALL RESTRICTED APPLICATION PACKAGES (AppContainer loaders), as
// %ProgramFiles% gives its subfolders; LOCAL SERVICE again by name, so audiodg loading the DLL
// does not hang on its token carrying Users. No CREATOR OWNER entry: nothing under it is
// writable by whoever creates it. OWNER RIGHTS is Administrators in production; it lets an
// unelevated test (withoutAdminOwner) build the level below. Protected: nothing inherits in.
inline constexpr wchar_t kProgramDirSddl[] =
    L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;FA;;;OW)(A;OICI;0x1200a9;;;BU)(A;OICI;0x1200a9;;;AC)"
    L"(A;OICI;0x1200a9;;;S-1-15-2-2)(A;OICI;0x1200a9;;;LS)";
// OpenMic.exe and OpenMicApo.dll: the same grants on the file itself.
inline constexpr wchar_t kProgramFileSddl[] =
    L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)(A;;0x1200a9;;;BU)(A;;0x1200a9;;;AC)"
    L"(A;;0x1200a9;;;S-1-15-2-2)(A;;0x1200a9;;;LS)";

struct InstallPaths {
    std::wstring programDir;            // %ProgramFiles%\Galactrex\OpenMic
    std::wstring dataDir;               // %ProgramData%\Galactrex\OpenMic (sys::dataDir())
    std::span<const uint8_t> exeBytes;  // OpenMic.exe as verified by readModuleFile(); must outlive the call
    std::span<const uint8_t> dllBytes;  // OpenMicApo.dll, extracted to programDir; must outlive the call
    SnapshotScope snapshotScope;        // what the "before install" snapshot covers
    // Test seams; realInstallPaths() leaves both at their production values.
    // true: what this run creates gets the O:BA owner of its descriptor. Only an elevated token
    // can assign it, so unelevated tests set false and own what they create themselves.
    bool assignAdministratorsOwner = true;
    // Whether the owner of an existing data folder level or install.snap (named by path) is
    // trusted. Empty: administratorsOrSystem(), the only production rule. Unelevated tests can
    // create nothing owned by anyone but their own user, so they decide per path.
    std::function<bool(const std::wstring& path, PSID owner)> trustedOwner;
    // The shortcuts to OpenMic.exe for every user: Start menu and desktop. Empty: none.
    std::wstring startMenuLink, desktopLink;
};

// True for Administrators and SYSTEM: the owners an existing level or install.snap may have.
bool administratorsOrSystem(PSID sid);

// The real locations, for OpenMic.exe. A path that cannot be resolved is left empty, which
// install() refuses.
InstallPaths realInstallPaths(std::span<const uint8_t> exeBytes, std::span<const uint8_t> dllBytes);

// The bytes of the file a loaded module came from, read through one handle that stays open
// without write or delete sharing for as long as the object lives, so the file cannot change or
// be renamed meanwhile. The file a path names can be swapped after UAC consent (the exe usually
// sits in a user-writable folder), so the file is proven to be the module's own image file
// (NtAreMappedFilesTheSame on the module and a view of the opened file) and its PE header
// (TimeDateStamp, SizeOfImage, CheckSum) must match the loaded one. Authenticode verification of
// the bytes joins this when OpenMic is signed.
struct ModuleFile {
    std::vector<uint8_t> bytes;
    std::unique_ptr<void, decltype(&CloseHandle)> handle{nullptr, &CloseHandle};
};
// ERROR_NOT_SAME_OBJECT when path is not the module's image file, ERROR_BAD_EXE_FORMAT when the
// headers disagree, otherwise the Win32 error of the failing call.
DWORD readModuleFile(HMODULE module, const std::wstring& path, ModuleFile& out);
// The same for the path the module reports for itself.
DWORD readModuleFile(HMODULE module, ModuleFile& out);

enum class InstallStep : uint8_t { None, Check, ProgramFiles, Registry, DataFolder, UninstallEntry, Dll, Audio };

struct InstallResult {
    bool ok = false;
    InstallStep failedStep = InstallStep::None;
    DWORD error = ERROR_SUCCESS;  // the Win32 code of the failure
    // What failed; on success, anything worth knowing (a dependent service that did not start).
    std::wstring detail;
    // When !ok: true when every change this run made was undone. Changes made by an earlier run
    // are never undone (an update that fails leaves the previous install as it was).
    bool rolledBack = true;
    // A folder level (Program Files or ProgramData) or installed file that already existed
    // failed the checks; nothing was changed.
    bool refusedFolder = false;
    // The DLL on disk differed from the new one, so Windows Audio was stopped to replace it and
    // started again.
    bool restartedAudio = false;
    // Windows Audio was stopped for the DLL swap and did not start again: the user has no sound
    // until it starts.
    bool audioStopped = false;
    // When !ok: the new install is complete and was kept (only audio failed to start after the
    // swap; undoing would need audio stopped again).
    bool kept = false;
};

// Installs or updates OpenMic (see the top of this file). Idempotent: a second run with the same
// files changes nothing. The snapshot of hklm, hkcu and paths.snapshotScope is taken before any
// change and saved as install.snap unless a readable, trusted install.snap is already there, so
// it always describes the machine before the first install, which uninstall's zero-junk report
// compares against. Windows Audio is restarted (through services) only when an OpenMicApo.dll
// that differs from the new one is already in programDir: audiodg may have it loaded. A fresh
// install writes no mic settings and needs no restart. If any step fails, everything this run
// changed is undone (InstallResult::rolledBack says whether that worked).
InstallResult install(IRegistry& hklm, IRegistry& hkcu, IServiceControl& services, const InstallPaths& paths);

struct UninstallCoreResult {
    bool ok = false;
    DWORD error = ERROR_SUCCESS;  // the first failure; later steps still ran
    std::wstring detail;
};

// The exact reverse of install(): removes OpenMicApo.dll, the Apps & Features entry, the whole
// data folder (and its parent when that is left empty), both CLSIDs' CLSID and
// AudioProcessingObjects keys, and the program folder with install.snap (and its parent when
// left empty). Missing pieces are fine, so it can finish an interrupted run. Never follows a
// junction, symlink or registry link: a link is removed itself, its target is left alone; a
// vendor folder that is a link is left alone and reported. A file with other names (a hard link)
// loses only its name here and keeps its attributes; a read-only one is left and reported. Does
// not touch any mic's FxProperties or the audio services. The real uninstall is uninstall() plus
// removeProgramFolder() below, which do; this stays the plain reverse of install().
UninstallCoreResult uninstallCore(IRegistry& hklm, const InstallPaths& paths);

// The process exit code for an install result.
ExitCode exitCodeFor(const InstallResult& result);

// ---------------------------------------------------------------------------------------------
// Adding and removing a mic (spec section 10b.4)
//
// addMic puts OpenMic on one capture endpoint. In order: the endpoint is classified again from
// hklm (the caller's Mic may be stale); the data folder levels (Galactrex, OpenMic, mics, which
// install() created) are opened and checked exactly as install() checks them, refused when unsafe;
// mics\{GUID}.backup is written (see below); mics\{GUID}.omic gets the Broadcast voice unless the
// mic already has settings; Windows Audio is stopped; the recipe is written to the endpoint's
// FxProperties; Windows Audio is started; and the values are read back with audio running, because
// AudioEndpointBuilder can write an endpoint's settings back while it stops. The recipe:
//   {d04e05a6-594b-4fb6-a80d-01af5eed7d1d},1  REG_SZ  the LFX CLSID (a vendor's LFX is chained)
//   {d04e05a6-594b-4fb6-a80d-01af5eed7d1d},5  REG_SZ  the SFX CLSID (a vendor's SFX is chained)
//   {d3993a3f-99c2-4402-b5ec-a92a0367664b},5  REG_MULTI_SZ  Default, Communications, Speech, only
//                                              when absent: an existing list is kept as it is
// ",0" is never written (docs/ENGINE-NOTES.md, question 5). If anything fails, everything the call
// changed is undone; a value is put back only while it still holds what the call wrote.
//
// The .backup records those three values as they were (common/backup_file.h). A value that already
// holds OpenMic's own (a re-apply after a driver wiped one slot) keeps the entry of the existing
// trusted backup, or "absent" without one: OpenMic's CLSID is never recorded as an original. It is
// created through the held mics folder with kBackupFileSddl, so only administrators can change it.
// An existing .backup is trusted only when it is a plain file with one name, owned by
// Administrators or SYSTEM, changeable by nobody else, parses, and names this endpoint; anything
// else is deleted and never restored from, because the elevated removeMic would otherwise write
// bytes a standard user chose into HKLM.
//
// removeMic, per recipe value: one that still holds OpenMic's is restored from the trusted backup
// (exact type and bytes, or deleted when the backup says absent) or deleted when there is no
// trusted entry; one that no longer holds OpenMic's (a driver rewrote it) is left alone. Only the
// three recipe names are ever restored, whatever the file lists. Windows Audio is stopped for the
// writes and started after, and the result is read back. Then .omic and .backup are deleted. A mic
// with nothing of OpenMic's left changes nothing and restarts nothing.
//
// Neither call touches the mic's shared block: clearing chainFailed after a re-add is the app's job
// when it checks the mic again (Ruling 103).

// .backup: owned by Administrators; SYSTEM and Administrators full control, LOCAL SERVICE (the APO
// in audiodg) and signed-in users read. Protected, so the mics folder's user-modify ACE does not
// reach it. OWNER RIGHTS is Administrators in production; it lets an unelevated test
// (withoutAdminOwner) read back and delete what it wrote.
inline constexpr wchar_t kBackupFileSddl[] = L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)(A;;FR;;;LS)(A;;FR;;;IU)";

struct MicResult {
    bool ok = false;
    DWORD error = ERROR_SUCCESS;  // the Win32 code of the failure
    std::wstring detail;          // what failed; on success, anything worth knowing
    // When !ok: true when every change this call made was undone.
    bool rolledBack = true;
    // A data folder level that already existed failed install()'s checks; nothing was changed.
    bool refusedFolder = false;
    // Windows Audio was stopped and started again for the FxProperties writes.
    bool restartedAudio = false;
    // Windows Audio did not start again: the user has no sound until it starts.
    bool audioStopped = false;
};

// paths: dataDir and the two test seams are used; the program folder and the bytes are not.
MicResult addMic(IRegistry& hklm, IServiceControl& services, const InstallPaths& paths, const Mic& mic);
MicResult removeMic(IRegistry& hklm, IServiceControl& services, const InstallPaths& paths, const Mic& mic);

// The mics among those given (from listMics) that OpenMic added, according to a trusted .backup,
// whose ,1 or ,5 slot no longer holds an OpenMic CLSID, or whose mode list OpenMic wrote is gone:
// a driver or Windows update rewrote them, and the app offers to add the mic again. A data folder
// that is missing or fails the checks, or a mic without an FxProperties key, gives none.
std::vector<Mic> micsNeedingReapply(IRegistry& hklm, const InstallPaths& paths, const std::vector<Mic>& mics);

// The process exit code for an add-mic or remove-mic result.
ExitCode exitCodeFor(const MicResult& result);

// ---------------------------------------------------------------------------------------------
// Uninstalling (spec section 6 "Uninstall")
//
// The whole flow, in OpenMic.exe:
//   --uninstall (as the user who clicked) starts the same exe elevated with --elevated uninstall,
//     removes its own user's Run value once the administrator prompt is accepted, and exits
//     without waiting, so its image no longer holds the program folder.
//   --elevated uninstall runs uninstall() below. Unless it removed nothing, it copies its own
//     verified image into a new admin-only folder next to the Galactrex one (stageUninstallHelper)
//     and starts that copy with --elevated finish-uninstall, then exits. Elevated code never runs
//     from a folder a standard user can write (Ruling 108).
//   --elevated finish-uninstall waits for its parent, reads install.snap (readInstallSnapshot),
//     deletes the program folder (removeProgramFolder), takes a snapshot of the machine now,
//     shows the zero-junk result against install.snap, and has cmd.exe delete its own folder once
//     it has exited. Both snapshots are taken elevated, by the same account.

// The Start menu and desktop shortcuts (made after a good install, by OpenMic.exe --elevated
// install). ERROR_SUCCESS, or the first failure; the other one is still tried.
DWORD createShortcuts(const InstallPaths& paths);
// Removes each shortcut that points at <programDir>\OpenMic.exe; a file of that name pointing
// anywhere else is someone else's and stays. ERROR_SUCCESS also when there is none.
DWORD removeShortcuts(const InstallPaths& paths);
// The path a .lnk points at; empty when it cannot be read.
std::wstring shortcutTarget(const std::wstring& link);

// HKLM and HKCU: Run values OpenMic may own (start with Windows, off by default). Only the value
// named kRunValueName whose data names the installed OpenMic.exe is OpenMic's.
inline constexpr wchar_t kRunKey[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr wchar_t kRunValueName[] = L"OpenMic";
// The uninstall helper's folder, next to %ProgramFiles%\Galactrex: this prefix and the parent's pid.
inline constexpr wchar_t kUninstallHelperPrefix[] = L"OpenMic-uninstall-";
// The helper folder and the helper exe: owned by Administrators; SYSTEM and Administrators only.
// OWNER RIGHTS is Administrators in production; it lets an unelevated test read back what it made.
inline constexpr wchar_t kHelperDirSddl[] = L"O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;;FA;;;OW)";
inline constexpr wchar_t kHelperFileSddl[] = L"O:BAD:P(A;;FA;;;SY)(A;;FA;;;BA)(A;;FA;;;OW)";

struct UninstallReport {
    bool ok = false;               // everything uninstall() is responsible for is gone
    bool removedAnything = false;  // false: nothing was changed (see detail)
    DWORD error = ERROR_SUCCESS;   // the first failure
    std::wstring detail;           // every problem, "; "-separated
    // Endpoint GUIDs OpenMic was taken off.
    std::vector<std::wstring> mics;
    // Of those, the ones that lost OpenMic's values with no trusted backup to restore from: their
    // original filter settings, if they had any, could not be put back (Ruling 111).
    std::vector<std::wstring> micsWithoutBackup;
    // The data folder failed install()'s checks, so no backup in it was trusted.
    bool unsafeDataFolder = false;
    bool restartedAudio = false;
    // Windows Audio did not start again: the user has no sound until it starts.
    bool audioStopped = false;
};

// Takes OpenMic off every capture endpoint and removes everything but the program folder: in
// order, with Windows Audio stopped once around all of it (Ruling 110), every endpoint under
// MMDevices\Audio\Capture (whatever its state; Ruling 109) whose LFX or SFX slot holds an OpenMic
// CLSID, or that has a trusted .backup, gets removeMic's per-value rule; if any of those writes
// fails, the ones made are put back, audio is started and nothing else changes. Then
// OpenMicApo.dll, the Apps & Features entry, the data folder, both CLSIDs' registration and the
// Run values that name the installed exe (HKLM, and hkcu's) are removed, audio is started, and
// every mic is read back. Past that first removal a failure is noted and the rest still runs;
// running it again finishes an interrupted uninstall. A data folder that fails install()'s checks
// is not read (no backup in it is trusted), only deleted, links as links (Ruling 111).
UninstallReport uninstall(IRegistry& hklm, IRegistry& hkcu, IServiceControl& services, const InstallPaths& paths);

// Deletes reg's Run value kRunValueName when its data names <programDir>\OpenMic.exe; a value of
// that name that does not is someone else's and stays. ERROR_SUCCESS also when there is none.
DWORD removeRunValue(IRegistry& reg, const InstallPaths& paths);

// Start with Windows, the app menu's switch (off by default): hkcu's Run value kRunValueName set to
// the quoted <programDir>\OpenMic.exe and --startup, or, to turn it off, removeRunValue. The Run key
// is created when missing. ERROR_PATH_NOT_FOUND when paths has no program folder.
DWORD setStartWithWindows(IRegistry& hkcu, const InstallPaths& paths, bool on);
// hkcu's Run value kRunValueName names the installed exe.
bool startsWithWindows(IRegistry& hkcu, const InstallPaths& paths);

// The program folder (OpenMic.exe, install.snap and anything else in it) and its Galactrex parent
// when that is left empty, through held handles, never following a link. A file still mapped by
// a process that is exiting is retried for up to kServiceTimeoutMs.
UninstallCoreResult removeProgramFolder(const InstallPaths& paths);

// install.snap from the program folder, through the checked Program Files levels (install()'s
// checks), and only when it is a plain file with one name, owned by Administrators or SYSTEM,
// changeable by administrators only, and decodes (Ruling 107). ERROR_FILE_NOT_FOUND when there is
// none, ERROR_INVALID_OWNER / ERROR_INVALID_ACL / ERROR_INVALID_DATA when it is not trusted;
// detail says what failed.
DWORD readInstallSnapshot(const InstallPaths& paths, Snapshot& out, std::wstring& detail);

// Creates <Program Files>\OpenMic-uninstall-<id> (kHelperDirSddl, set at creation, through the
// held Program Files handle) and writes exe into it as OpenMic.exe (kHelperFileSddl). Program
// Files is parentOf(parentOf(paths.programDir)). exeOut gets the helper's full path.
DWORD stageUninstallHelper(const InstallPaths& paths, unsigned long id, std::span<const uint8_t> exe,
                           std::wstring& exeOut);

// The process exit code for an uninstall result.
ExitCode exitCodeFor(const UninstallReport& result);

}  // namespace om::install
