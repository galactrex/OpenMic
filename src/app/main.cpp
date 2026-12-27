// OpenMic.exe: picks the mode from the command line.
//   --render-still <out.png> [--size WxH] [--scale S] --fixture <dir>   the first screen as a PNG
//   --snapshot <file> | --junkdiff <before> <after>                     zero-junk evidence
//   --elevated install                                                  install or update
//   --elevated add-mic <endpoint GUID> | remove-mic <endpoint GUID>     put OpenMic on a mic, or take it off
//   --uninstall                                                         remove OpenMic (Apps & Features runs this)
//   --startup                                                           the window, started at sign-in (start with Windows)
//   --update                                                            a downloaded new version puts itself in place
//   --elevated uninstall | finish-uninstall <handle>                    its elevated parts (installer.h)
//   (no arguments)                                                      the window
// Every exit code is an om::install::ExitCode.
//
// OpenMic.exe is a GUI program: cmd.exe starts it and returns at once, so %ERRORLEVEL% is only
// its exit code under `start /wait OpenMic.exe ...` (PowerShell waits when the output is piped,
// or with Start-Process -Wait -PassThru).
#include "app/install/endpoints.h"
#include "app/install/installer.h"
#include "app/install/registry.h"
#include "app/install/services.h"
#include "app/install/snapshot.h"
#include "app/ui/flow.h"
#include "app/ui/instance.h"
#include "app/ui/still.h"
#include "app/ui/strings.h"
#include "app/update/handover.h"
#include "app/update/updater.h"
#include "embedded.h"
#include "window.h"

#include <windows.h>

#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cwchar>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using om::install::ExitCode;

namespace {

int code(ExitCode c) { return static_cast<int>(c); }

bool usable(HANDLE h) { return h != nullptr && h != INVALID_HANDLE_VALUE; }

// The exe is a GUI program, so it starts without a console. Text goes to the console of whoever
// started it (a terminal), or through a redirected handle. No console of our own is opened: it
// would vanish with the process before anyone could read it. True when stderr leads somewhere.
bool bindConsole() {
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return usable(GetStdHandle(STD_ERROR_HANDLE));
    // A redirected handle stays as it is; only a missing one is pointed at the console.
    for (const DWORD which : {STD_OUTPUT_HANDLE, STD_ERROR_HANDLE}) {
        if (usable(GetStdHandle(which))) continue;
        const HANDLE con = CreateFileW(L"CONOUT$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       nullptr, OPEN_EXISTING, 0, nullptr);
        if (con != INVALID_HANDLE_VALUE) SetStdHandle(which, con);
    }
    return true;
}

// One line to stdout or stderr: UTF-16 to a console, UTF-8 to a file or pipe.
void say(DWORD which, std::wstring_view line) {
    const HANDLE out = GetStdHandle(which);
    if (!usable(out)) return;
    const std::wstring text = std::wstring(line) + L"\r\n";
    DWORD mode = 0, written = 0;
    if (GetConsoleMode(out, &mode)) {
        WriteConsoleW(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
        return;
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return;
    std::string bytes(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), n, nullptr, nullptr);
    WriteFile(out, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
}

void out(std::wstring_view line) { say(STD_OUTPUT_HANDLE, line); }
void err(std::wstring_view line) { say(STD_ERROR_HANDLE, line); }

int usage() {
    err(L"Usage: OpenMic.exe --render-still <out.png> [--size WxH] [--scale S] --fixture <dir>");
    err(L"       OpenMic.exe --snapshot <file>");
    err(L"       OpenMic.exe --junkdiff <before> <after>");
    err(L"       OpenMic.exe --elevated install");
    err(L"       OpenMic.exe --elevated add-mic <endpoint GUID>");
    err(L"       OpenMic.exe --elevated remove-mic <endpoint GUID>");
    err(L"       OpenMic.exe --uninstall");
    return code(ExitCode::Usage);
}

// A whole-string float: "1.5" yes, "1.5x", "" or "abc" no.
bool parseFloat(const wchar_t* s, wchar_t stop, float& v, const wchar_t** rest = nullptr) {
    wchar_t* end = nullptr;
    v = std::wcstof(s, &end);
    if (end == s || *end != stop) return false;
    if (rest) *rest = end;
    return true;
}

int renderStillMode(int argc, wchar_t** argv) {
    if (argc < 3) return usage();
    const std::wstring png = argv[2];
    om::ui::StillOptions opt;
    for (int i = 3; i < argc; i += 2) {
        if (i + 1 >= argc) return usage();
        const std::wstring_view flag = argv[i];
        const wchar_t* v = argv[i + 1];
        if (flag == L"--size") {
            const wchar_t* x = nullptr;
            float w = 0, h = 0;
            if (!parseFloat(v, L'x', w, &x) && !parseFloat(v, L'X', w, &x)) return usage();
            if (!parseFloat(x + 1, L'\0', h)) return usage();
            opt.widthDip = w;
            opt.heightDip = h;
        } else if (flag == L"--scale") {
            if (!parseFloat(v, L'\0', opt.scale)) return usage();
        } else if (flag == L"--fixture") {
            opt.fixtureDir = v;
        } else {
            return usage();
        }
    }
    if (opt.fixtureDir.empty() || !(opt.widthDip > 0) || !(opt.heightDip > 0) || !(opt.scale > 0)) return usage();
    std::wstring error;
    if (!om::ui::renderStill(opt, png, &error)) {
        err(L"Could not render the still: " + error);
        return code(ExitCode::RenderFailed);
    }
    out(L"Wrote " + png);
    return code(ExitCode::Ok);
}

bool processIsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION e{};
    DWORD len = 0;
    const BOOL ok = GetTokenInformation(token, TokenElevation, &e, sizeof(e), &len);
    CloseHandle(token);
    return ok && e.TokenIsElevated != 0;
}

// <programDir>\OpenMic.exe: the copy an install replaces and an uninstall removes.
std::wstring installedExe() {
    const om::install::InstallPaths p = om::install::realInstallPaths({}, {});
    return p.programDir.empty() ? std::wstring() : p.programDir + L"\\" + om::install::kExeName;
}

int installMode() {
    if (!processIsElevated()) {
        err(L"Installing needs administrator rights; nothing was changed.");
        return code(ExitCode::NotElevated);
    }
    const std::span<const uint8_t> dll = om::app::embeddedDll();
    if (dll.empty()) {
        err(L"This OpenMic.exe carries no OpenMicApo.dll; nothing was changed.");
        return code(ExitCode::NoEmbeddedDll);
    }
    // The exe copied to Program Files is what the Apps & Features entry later runs elevated, so
    // its bytes come from the running image itself, through a handle held until install is done.
    om::install::ModuleFile exe;
    const DWORD verified = om::install::readModuleFile(GetModuleHandleW(nullptr), exe);
    if (verified != ERROR_SUCCESS) {
        err(L"Could not prove that OpenMic.exe on disk is the program that is running (error " +
            std::to_wstring(verified) + L"); nothing was changed.");
        return code(ExitCode::ExeNotVerified);
    }
    // An open OpenMic window holds the installed exe: ask it to save and quit first (Ruling 121).
    if (!om::ui::closeRunningInstance(om::ui::kInstanceMutex, om::app::kWindowClass, 10000, installedExe().c_str())) {
        err(L"OpenMic is still open. Close it, then run the update again. Nothing was changed.");
        return code(ExitCode::AppRunning);
    }
    const std::unique_ptr<om::install::IRegistry> hklm = om::install::win32Registry(HKEY_LOCAL_MACHINE);
    const std::unique_ptr<om::install::IRegistry> hkcu = om::install::win32Registry(HKEY_CURRENT_USER);
    const std::unique_ptr<om::install::IServiceControl> services = om::install::win32ServiceControl();
    const om::install::InstallPaths paths = om::install::realInstallPaths(exe.bytes, dll);
    const om::install::InstallResult r = om::install::install(*hklm, *hkcu, *services, paths);
    if (r.ok) {
        // Shortcuts last, outside the install's undo: a missing shortcut is reported, never a reason
        // to take a working install back.
        if (const DWORD e = om::install::createShortcuts(paths); e != ERROR_SUCCESS)
            err(L"The Start menu or desktop shortcut could not be made (error " + std::to_wstring(e) + L").");
        out(L"OpenMic is installed in " + paths.programDir + (r.restartedAudio ? L" (Windows Audio was restarted)." : L"."));
        if (!r.detail.empty()) out(r.detail);
    } else {
        err(L"Install failed: " + r.detail + L" (error " + std::to_wstring(r.error) + L").");
        if (r.kept)
            err(L"The new version is in place.");
        else if (r.refusedFolder)
            err(L"Nothing was changed.");
        else
            err(r.rolledBack ? L"Every change this run made was undone." : L"Some changes could not be undone; see above.");
    }
    return code(om::install::exitCodeFor(r));
}

// add-mic / remove-mic: the endpoint comes from Windows' own list of active capture devices, so
// the GUID on the command line can only name a mic that exists.
int micMode(bool add, const std::wstring& guid) {
    if (!processIsElevated()) {
        err(L"Changing a mic needs administrator rights; nothing was changed.");
        return code(ExitCode::NotElevated);
    }
    const std::unique_ptr<om::install::IRegistry> hklm = om::install::win32Registry(HKEY_LOCAL_MACHINE);
    HRESULT listed = S_OK;
    const std::vector<om::install::Mic> mics = om::install::listMics(*hklm, &listed);
    const om::install::Mic* mic = nullptr;
    for (const om::install::Mic& m : mics)
        if (CompareStringOrdinal(m.guid.c_str(), -1, guid.c_str(), -1, TRUE) == CSTR_EQUAL) mic = &m;
    if (!mic) {
        err(L"No active microphone has the ID " + guid + (FAILED(listed) ? L" (the device list was incomplete)" : L"") +
            L"; nothing was changed.");
        return code(ExitCode::MicNotFound);
    }
    const std::unique_ptr<om::install::IServiceControl> services = om::install::win32ServiceControl();
    const om::install::InstallPaths paths = om::install::realInstallPaths({}, {});
    const om::install::MicResult r =
        add ? om::install::addMic(*hklm, *services, paths, *mic) : om::install::removeMic(*hklm, *services, paths, *mic);
    if (r.ok) {
        out((add ? L"OpenMic is on " : L"OpenMic is off ") + mic->name +
            (r.restartedAudio ? L" (Windows Audio was restarted)." : L"."));
        if (!r.detail.empty()) out(r.detail);
    } else {
        err((add ? L"Adding " : L"Removing ") + mic->name + L" failed: " + r.detail + L" (error " + std::to_wstring(r.error) +
            L").");
        if (r.refusedFolder)
            err(L"Nothing was changed.");
        else
            err(r.rolledBack ? L"Every change this run made was undone." : L"Some changes could not be undone; see above.");
    }
    return code(om::install::exitCodeFor(r));
}

// The uninstall modes run from Apps & Features or behind the administrator prompt, and the
// console they may have attached to can belong to a process that already left, so what the
// person must see always goes to a message box too.
void tell(bool console, bool problem, const std::wstring& text) {
    if (console) say(problem ? STD_ERROR_HANDLE : STD_OUTPUT_HANDLE, text);
    MessageBoxW(nullptr, text.c_str(), L"OpenMic", MB_OK | (problem ? MB_ICONWARNING : MB_ICONINFORMATION));
}

std::wstring modulePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return {};
        if (n < path.size()) return path.substr(0, n);
        if (path.size() >= 32768) return {};
        path.resize(path.size() * 2);
    }
}

std::wstring systemDir() {
    wchar_t dir[MAX_PATH + 1] = {};
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH + 1);
    return n > 0 && n <= MAX_PATH ? std::wstring(dir, n) : std::wstring();
}

int elevatedUninstallMode(bool console);

// The window of any OpenMic in this session is still there (or on its way out).
bool windowOpen() {
    const HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, om::ui::kInstanceMutex);
    if (m) CloseHandle(m);
    return m != nullptr;
}

void openInstalled() {
    const std::wstring exe = installedExe();
    if (!exe.empty()) ShellExecuteW(nullptr, L"open", exe.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// This exe again with "--elevated install", behind the administrator prompt; its exit code.
int installElevated() {
    const std::wstring self = modulePath();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.hwnd = FindWindowW(om::app::kWindowClass, nullptr);  // the prompt belongs to the window the person clicked in
    sei.lpVerb = L"runas";
    sei.lpFile = self.c_str();
    sei.lpParameters = L"--elevated install";
    sei.nShow = SW_HIDE;
    if (self.empty()) return code(ExitCode::InstallFailed);
    if (!ShellExecuteExW(&sei)) return code(GetLastError() == ERROR_CANCELLED ? ExitCode::Cancelled : ExitCode::InstallFailed);
    if (!sei.hProcess) return code(ExitCode::InstallFailed);
    DWORD result = DWORD(code(ExitCode::InstallFailed));
    WaitForSingleObject(sei.hProcess, INFINITE);
    GetExitCodeProcess(sei.hProcess, &result);
    CloseHandle(sei.hProcess);
    return int(result);
}

// --update: the new version, started by the running one from its staging folder, as the person. It
// installs itself, which closes the old window, and then opens the installed copy again.
int updateMode(bool console) {
    // Held until the end, so the file Windows asks permission for is the one that runs here.
    om::install::ModuleFile exe;
    if (om::install::readModuleFile(GetModuleHandleW(nullptr), exe) != ERROR_SUCCESS) return code(ExitCode::ExeNotVerified);
    om::update::Handover h;
    h.install = installElevated;
    h.oldWindowOpen = windowOpen;
    h.tell = [console](int result) {
        const std::wstring text = om::ui::updateExitText(result);
        const bool installed = result == code(ExitCode::AudioNotRestarted);
        tell(console, true, installed ? text : std::wstring(om::ui::str::kUpdateFailedTitle) + L". " + text);
    };
    h.openInstalled = openInstalled;
    return om::update::handOver(h);
}

// --uninstall, as the person who asked for it: start this exe elevated and leave at once, so this
// process no longer holds the program folder (Ruling 108).
int uninstallMode(bool console) {
    // An open window (the tray, or start with Windows) maps the installed exe, and its folder could
    // not be removed: ask it to save and quit first, as the installer does.
    if (!om::ui::closeRunningInstance(om::ui::kInstanceMutex, om::app::kWindowClass, 10000, installedExe().c_str())) {
        tell(console, true, L"OpenMic is still open. Close it, then uninstall again. Nothing was changed.");
        return code(ExitCode::AppRunning);
    }
    if (processIsElevated()) return elevatedUninstallMode(console);
    const std::wstring self = modulePath();
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = self.c_str();
    sei.lpParameters = L"--elevated uninstall";
    sei.nShow = SW_SHOWNORMAL;
    if (self.empty() || !ShellExecuteExW(&sei)) {
        const DWORD e = self.empty() ? ERROR_FILE_NOT_FOUND : GetLastError();
        if (e == ERROR_CANCELLED) {
            if (console) out(L"Uninstall cancelled. Nothing was changed.");  // They just said no; no box.
            return code(ExitCode::Cancelled);
        }
        tell(console, true, L"Could not start the uninstall (error " + std::to_wstring(e) + L"). Nothing was changed.");
        return code(ExitCode::UninstallFailed);
    }
    om::update::clearStaging(om::update::stagingDir());
    // This person's own start-with-Windows entry; the elevated part may run as another account.
    const std::unique_ptr<om::install::IRegistry> hkcu = om::install::win32Registry(HKEY_CURRENT_USER);
    const DWORD e = om::install::removeRunValue(*hkcu, om::install::realInstallPaths({}, {}));
    if (e != ERROR_SUCCESS)
        tell(console, true, L"Could not remove OpenMic from starting with Windows (error " + std::to_wstring(e) + L").");
    if (console) out(L"Removing OpenMic. The result shows when it is done.");
    return code(ExitCode::Ok);
}

// --elevated uninstall: everything but the program folder, then the helper finishes from a copy
// of this exe in its own admin-only folder.
int elevatedUninstallMode(bool console) {
    if (!processIsElevated()) {
        tell(console, true, L"Removing OpenMic needs administrator rights. Nothing was changed.");
        return code(ExitCode::NotElevated);
    }
    const std::unique_ptr<om::install::IRegistry> hklm = om::install::win32Registry(HKEY_LOCAL_MACHINE);
    const std::unique_ptr<om::install::IRegistry> hkcu = om::install::win32Registry(HKEY_CURRENT_USER);
    const std::unique_ptr<om::install::IServiceControl> services = om::install::win32ServiceControl();
    const om::install::InstallPaths paths = om::install::realInstallPaths({}, {});
    const om::install::UninstallReport r = om::install::uninstall(*hklm, *hkcu, *services, paths);
    if (!r.removedAnything) {
        tell(console, true, L"OpenMic was not removed: " + r.detail + L". Nothing was changed.");
        return code(om::install::exitCodeFor(r));
    }
    // Shown now, while nothing waits on this process: the helper's report only sees what is left.
    if (!r.ok) tell(console, true, L"OpenMic is being removed, but some parts need attention: " + r.detail);

    // The helper runs from bytes proven to be this running image, in a folder only
    // administrators can write, and waits for this process to exit through an inherited handle.
    om::install::ModuleFile exe;
    DWORD e = om::install::readModuleFile(GetModuleHandleW(nullptr), exe);
    std::wstring helper;
    if (e == ERROR_SUCCESS) e = om::install::stageUninstallHelper(paths, GetCurrentProcessId(), exe.bytes, helper);
    HANDLE self = nullptr;
    if (e == ERROR_SUCCESS &&
        !DuplicateHandle(GetCurrentProcess(), GetCurrentProcess(), GetCurrentProcess(), &self, SYNCHRONIZE, TRUE, 0))
        e = GetLastError();
    if (e == ERROR_SUCCESS) {
        SIZE_T size = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
        std::vector<uint8_t> attrs(size);
        const auto list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof(si);
        si.lpAttributeList = list;
        PROCESS_INFORMATION pi{};
        wchar_t handleText[32] = {};
        swprintf_s(handleText, L"%llx", static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(self)));
        std::wstring cmd = L"\"" + helper + L"\" --elevated finish-uninstall " + handleText;
        const std::wstring helperDir = helper.substr(0, helper.rfind(L'\\'));
        // Only the wait handle is inherited.
        if (!InitializeProcThreadAttributeList(list, 1, 0, &size) ||
            !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &self, sizeof(self), nullptr, nullptr) ||
            !CreateProcessW(helper.c_str(), cmd.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT, nullptr,
                            helperDir.c_str(), &si.StartupInfo, &pi)) {
            e = GetLastError();
        } else {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        DeleteProcThreadAttributeList(list);
    }
    if (self) CloseHandle(self);
    if (e != ERROR_SUCCESS) {
        tell(console, true, L"OpenMic is removed, but its program folder " + paths.programDir +
                                L" could not be cleaned up (error " + std::to_wstring(e) + L"). Delete that folder to finish.");
        return code(ExitCode::UninstallIncomplete);
    }
    return code(om::install::exitCodeFor(r));
}

// --elevated finish-uninstall <handle>: the program folder, the zero-junk result, and this
// helper's own folder through cmd.exe once this process has exited.
int finishUninstallMode(bool console, const wchar_t* handleText) {
    if (!processIsElevated()) return code(ExitCode::NotElevated);
    wchar_t* end = nullptr;
    const unsigned long long raw = std::wcstoull(handleText, &end, 16);
    if (end == handleText || *end != L'\0') return usage();
    const HANDLE parent = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(raw));
    WaitForSingleObject(parent, om::install::kServiceTimeoutMs * 3);
    CloseHandle(parent);

    const om::install::InstallPaths paths = om::install::realInstallPaths({}, {});
    om::install::Snapshot before;
    std::wstring why;
    const DWORD baseline = om::install::readInstallSnapshot(paths, before, why);
    const om::install::UninstallCoreResult folder = om::install::removeProgramFolder(paths);

    const std::wstring self = modulePath();
    const std::wstring helperDir = self.substr(0, self.rfind(L'\\'));
    const std::wstring helperName = helperDir.substr(helperDir.rfind(L'\\') + 1);
    const std::unique_ptr<om::install::IRegistry> hklm = om::install::win32Registry(HKEY_LOCAL_MACHINE);
    const std::unique_ptr<om::install::IRegistry> hkcu = om::install::win32Registry(HKEY_CURRENT_USER);
    om::install::Snapshot after = om::install::take(*hklm, *hkcu, om::install::defaultScope());
    // This helper's own folder is still here; cmd.exe removes it after the report.
    std::erase_if(after.entries, [&](const auto& entry) {
        const om::install::Location& at = entry.first;
        return (at.kind == om::install::EntryKind::Folder || at.kind == om::install::EntryKind::File) &&
               at.where == L"%ProgramFiles%" &&
               CompareStringOrdinal(at.name.c_str(), static_cast<int>(std::min(at.name.size(), helperName.size())),
                                    helperName.c_str(), static_cast<int>(helperName.size()), TRUE) == CSTR_EQUAL &&
               (at.name.size() == helperName.size() || at.name[helperName.size()] == L'\\');
    });

    std::wstring text;
    bool clean = false;
    if (baseline != ERROR_SUCCESS) {
        text = L"OpenMic is removed. There is no trusted record of this PC from before the install (" + why +
               L"), so the zero-junk check could not run.";
    } else {
        // Only what is OpenMic's counts: a mic plugged in since, or another app's files, is not junk.
        const om::install::JunkReport report = om::install::junkReport(before, after);
        std::vector<std::wstring> lines = report.ours;
        const std::vector<std::wstring> blind = om::install::unseen(before, after);
        lines.insert(lines.end(), blind.begin(), blind.end());
        clean = lines.empty() && folder.ok;
        if (clean) {
            text = L"OpenMic is gone. Nothing is left behind: everything OpenMic touched matches this PC before it was installed.";
        } else {
            text = L"OpenMic is removed, but " + std::to_wstring(lines.size()) + L" of its traces differ from before the install:";
            constexpr size_t kShown = 12;
            for (size_t i = 0; i < lines.size() && i < kShown; ++i) text += L"\n" + lines[i];
            if (lines.size() > kShown) text += L"\n\u2026 and " + std::to_wstring(lines.size() - kShown) + L" more.";
        }
        if (!report.others.empty())
            text += L"\n(" + std::to_wstring(report.others.size()) +
                    L" other changes since the install belong to other devices or apps and were left alone.)";
    }
    if (!folder.ok) text += L"\nThe program folder could not be fully deleted: " + folder.detail;
    tell(console, !clean, text);

    // cmd.exe from System32, started from System32 with full paths, retries until this process is
    // gone and the folder can go, for about 30 seconds.
    const std::wstring sys = systemDir();
    if (!sys.empty()) {
        const std::wstring dir = L"\"" + helperDir + L"\"";
        std::wstring cmd = L"\"" + sys + L"\\cmd.exe\" /d /q /c for /l %i in (1,1,30) do @if exist " + dir +
                           L" (rd /s /q " + dir + L" 2>nul & if exist " + dir + L" \"" + sys +
                           L"\\PING.EXE\" -n 2 127.0.0.1 >nul)";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, sys.c_str(), &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    }
    return code(clean ? ExitCode::Ok : ExitCode::UninstallIncomplete);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show) {
    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return code(ExitCode::Usage);
    const std::unique_ptr<wchar_t*, decltype(&LocalFree)> argvGuard(argv, &LocalFree);

    const std::wstring_view mode = argc >= 2 ? argv[1] : L"";
    const bool startup = argc == 2 && mode == L"--startup";  // the Run value: Windows sign-in
    if (argc < 2 || startup) {
        if (om::app::runWindow(instance, show, startup) == 0) return code(ExitCode::Ok);
        MessageBoxW(nullptr, L"OpenMic could not open its window: this PC gave it no graphics device to draw with.",
                    L"OpenMic", MB_OK | MB_ICONWARNING);
        return code(ExitCode::RenderFailed);
    }
    const bool console = bindConsole();
    if (mode == L"--render-still") return renderStillMode(argc, argv);
    if (mode == L"--snapshot" || mode == L"--junkdiff") return om::install::runSnapshotCli(argc, argv);
    if (mode == L"--update" && argc == 2) return updateMode(console);
    if (mode == L"--uninstall" && argc == 2) return uninstallMode(console);
    if (mode == L"--elevated") {
        if (argc == 3 && std::wstring_view(argv[2]) == L"install") return installMode();
        if (argc == 4 && std::wstring_view(argv[2]) == L"add-mic") return micMode(true, argv[3]);
        if (argc == 4 && std::wstring_view(argv[2]) == L"remove-mic") return micMode(false, argv[3]);
        if (argc == 3 && std::wstring_view(argv[2]) == L"uninstall") return elevatedUninstallMode(console);
        if (argc == 4 && std::wstring_view(argv[2]) == L"finish-uninstall") return finishUninstallMode(console, argv[3]);
        return usage();
    }
    return usage();
}
