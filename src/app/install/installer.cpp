#include "app/install/installer.h"

#include "common/backup_file.h"
#include "common/ids.h"
#include "common/settings_file.h"
#include "dsp/presets.h"
#include "sys/acl.h"
#include "sys/paths.h"

#include <windows.h>

#include <aclapi.h>
#include <audioenginebaseapo.h>
#include <combaseapi.h>
#include <knownfolders.h>
#include <sddl.h>
#include <shlobj.h>
#include <winternl.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace om::install {

namespace {

constexpr wchar_t kClsidRoot[] = L"SOFTWARE\\Classes\\CLSID\\";
constexpr wchar_t kApoRoot[] = L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\";

// What the DLL's CRegAPOProperties declares for both objects (src/apo/apo_object.cpp kRegFlags);
// the registry copy must say the same.
constexpr DWORD kApoFlags = APO_FLAG_DEFAULT | APO_FLAG_INPLACE;
static_assert(kApoFlags == 0xF, "tools/dev-install.ps1 and the tests register Flags 0xF");

struct Role {
    GUID id;
    const wchar_t* name;  // as in the DLL's CRegAPOProperties
};
constexpr Role kRoles[] = {{common::CLSID_OpenMicLfx, L"OpenMic voice chain"},
                           {common::CLSID_OpenMicSfx, L"OpenMic system effects"}};

// Files larger than this are not an OpenMic build.
constexpr uint64_t kMaxFileBytes = 256ull << 20;
// Errors a file still mapped by a process that is exiting (audiodg after the stop) gives a writer.
constexpr DWORD kBusyErrors[] = {ERROR_SHARING_VIOLATION, ERROR_LOCK_VIOLATION, ERROR_USER_MAPPED_FILE};
constexpr DWORD kBusyRetryMs = 100;

std::wstring braced(const GUID& g) {
    wchar_t buf[39] = {};
    return StringFromGUID2(g, buf, 39) == 39 ? std::wstring(buf) : std::wstring();
}

// REG_SZ the way Windows writes it: with its terminating NUL.
RegValue sz(std::wstring_view s) {
    const auto* p = reinterpret_cast<const uint8_t*>(s.data());
    RegValue v{REG_SZ, std::vector<uint8_t>(p, p + s.size() * sizeof(wchar_t))};
    v.data.push_back(0);
    v.data.push_back(0);
    return v;
}

RegValue dword(DWORD x) {
    const auto* p = reinterpret_cast<const uint8_t*>(&x);
    return {REG_DWORD, std::vector<uint8_t>(p, p + sizeof(x))};
}

bool absent(DWORD e) { return e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND; }

std::wstring parentOf(const std::wstring& path) {
    const size_t cut = path.rfind(L'\\');
    return cut == std::wstring::npos || cut == 0 ? std::wstring() : path.substr(0, cut);
}

std::wstring withError(const std::wstring& what, DWORD e) { return what + L" (error " + std::to_wstring(e) + L")"; }

// ---------------------------------------------------------------------------------------------
// Files

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    Handle() = default;
    // NtCreateFile reports failure as nullptr, CreateFileW as INVALID_HANDLE_VALUE; both mean empty.
    explicit Handle(HANDLE x) : h(x == nullptr ? INVALID_HANDLE_VALUE : x) {}
    ~Handle() { reset(); }
    Handle(Handle&& o) noexcept : h(std::exchange(o.h, INVALID_HANDLE_VALUE)) {}
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) {
            reset();
            h = std::exchange(o.h, INVALID_HANDLE_VALUE);
        }
        return *this;
    }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    bool valid() const { return h != INVALID_HANDLE_VALUE; }
    void reset() {
        if (valid()) CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
};

DWORD readHandle(HANDLE f, std::vector<uint8_t>& out) {
    out.clear();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size)) return GetLastError();
    if (size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > kMaxFileBytes) return ERROR_FILE_TOO_LARGE;
    out.resize(static_cast<size_t>(size.QuadPart));
    LARGE_INTEGER zero{};
    if (!SetFilePointerEx(f, zero, nullptr, FILE_BEGIN)) return GetLastError();
    size_t done = 0;
    while (done < out.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(out.size() - done, 1u << 20));
        if (!ReadFile(f, out.data() + done, want, &got, nullptr)) return GetLastError();
        if (got == 0) return ERROR_HANDLE_EOF;
        done += got;
    }
    return ERROR_SUCCESS;
}

// ---------------------------------------------------------------------------------------------
// Ownership and ACL checks

bool isTrustedInstaller(PSID sid) {
    LPWSTR text = nullptr;
    if (!ConvertSidToStringSidW(sid, &text)) return false;
    const std::unique_ptr<wchar_t, decltype(&LocalFree)> guard(text, &LocalFree);
    return CompareStringOrdinal(text, -1, L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", -1,
                                TRUE) == CSTR_EQUAL;
}

// The holders of an allow ACE that may change an object without being listed as a grant:
// SYSTEM, Administrators, TrustedInstaller and, for the object itself, OWNER RIGHTS (the owner,
// who is checked first). An inheritable OWNER RIGHTS ACE reaches the owners of children, who may
// be standard users, so it counts as anybody's there.
bool adminHolder(PSID sid, bool forChildren) {
    return IsWellKnownSid(sid, WinLocalSystemSid) || IsWellKnownSid(sid, WinBuiltinAdministratorsSid) ||
           isTrustedInstaller(sid) || (!forChildren && IsWellKnownSid(sid, WinCreatorOwnerRightsSid));
}

// Rights that change an object or what is in it, its descriptor or its owner.
constexpr ACCESS_MASK kChange = FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_EA | FILE_WRITE_ATTRIBUTES |
                                FILE_DELETE_CHILD | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;

// A grant to someone other than adminHolder() that a descriptor makes on purpose, either to the
// object itself or (forChildren) to what is later created in it.
struct Grant {
    std::vector<uint8_t> sid;
    ACCESS_MASK mask;
    bool forChildren;
};

bool appliesToObject(BYTE flags) { return (flags & INHERIT_ONLY_ACE) == 0; }
bool appliesToChildren(BYTE flags) { return (flags & (OBJECT_INHERIT_ACE | CONTAINER_INHERIT_ACE)) != 0; }

// The grants sddl makes to anyone but adminHolder(): for the data folder, the signed-in users'
// modify grant and LOCAL SERVICE's read, to the folder and to its children. An existing level
// may grant those SIDs those rights and no more.
DWORD grantsOf(const wchar_t* sddl, std::vector<Grant>& out) {
    out.clear();
    const sys::SecurityDescriptor sd(sddl);
    if (!sd.valid()) return GetLastError();
    BOOL present = FALSE, defaulted = FALSE;
    PACL dacl = nullptr;
    if (!GetSecurityDescriptorDacl(sd.get(), &present, &dacl, &defaulted)) return GetLastError();
    if (!present || !dacl) return ERROR_INVALID_ACL;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(dacl, i, &ace)) return GetLastError();
        const auto* header = static_cast<const ACE_HEADER*>(ace);
        if (header->AceType != ACCESS_ALLOWED_ACE_TYPE) continue;
        const auto* allow = static_cast<const ACCESS_ALLOWED_ACE*>(ace);
        const PSID sid = const_cast<DWORD*>(&allow->SidStart);
        const auto* bytes = static_cast<const uint8_t*>(sid);
        const std::vector<uint8_t> copy(bytes, bytes + GetLengthSid(sid));
        if (appliesToObject(header->AceFlags) && !adminHolder(sid, false)) out.push_back({copy, allow->Mask, false});
        if (appliesToChildren(header->AceFlags) && !adminHolder(sid, true)) out.push_back({copy, allow->Mask, true});
    }
    return ERROR_SUCCESS;
}

// ERROR_INVALID_OWNER unless the object open in h has an owner trusted says yes to.
DWORD checkOwner(HANDLE h, const std::function<bool(PSID)>& trusted) {
    PSID owner = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    const DWORD e = GetSecurityInfo(h, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION, &owner, nullptr, nullptr, nullptr, &raw);
    if (e != ERROR_SUCCESS) return e;
    const std::unique_ptr<void, decltype(&LocalFree)> sd(raw, &LocalFree);
    return owner && trusted(owner) ? ERROR_SUCCESS : ERROR_INVALID_OWNER;
}

// ERROR_INVALID_ACL when the DACL lets anyone but adminHolder() change the object beyond the
// grants listed in allowed: a NULL DACL, an allow ACE for another SID with any kChange right
// that no grant covers, or an allow ACE of a kind this does not evaluate (object or callback
// ACEs). With children, the ACEs that will reach what is later created in the folder are held to
// the forChildren grants the same way (for the data folder, where users create files).
DWORD checkOnlyTrustedWrite(HANDLE h, const std::vector<Grant>& allowed, bool children) {
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR raw = nullptr;
    const DWORD e = GetSecurityInfo(h, SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &raw);
    if (e != ERROR_SUCCESS) return e;
    const std::unique_ptr<void, decltype(&LocalFree)> sd(raw, &LocalFree);
    if (!dacl) return ERROR_INVALID_ACL;
    for (DWORD i = 0; i < dacl->AceCount; ++i) {
        void* ace = nullptr;
        if (!GetAce(dacl, i, &ace)) return GetLastError();
        const auto* header = static_cast<const ACE_HEADER*>(ace);
        switch (header->AceType) {
        case ACCESS_DENIED_ACE_TYPE:
        case ACCESS_DENIED_OBJECT_ACE_TYPE:
        case ACCESS_DENIED_CALLBACK_ACE_TYPE:
        case ACCESS_DENIED_CALLBACK_OBJECT_ACE_TYPE:
            continue;  // a deny only takes rights away
        case ACCESS_ALLOWED_ACE_TYPE: {
            const auto* allow = static_cast<const ACCESS_ALLOWED_ACE*>(ace);
            if ((allow->Mask & kChange) == 0) continue;
            const PSID sid = const_cast<DWORD*>(&allow->SidStart);
            const auto covered = [&](bool forChildren) {
                if (adminHolder(sid, forChildren)) return true;
                return std::any_of(allowed.begin(), allowed.end(), [&](const Grant& g) {
                    return g.forChildren == forChildren && EqualSid(sid, const_cast<uint8_t*>(g.sid.data())) &&
                           (allow->Mask & ~g.mask) == 0;
                });
            };
            if (appliesToObject(header->AceFlags) && !covered(false)) return ERROR_INVALID_ACL;
            if (children && appliesToChildren(header->AceFlags) && !covered(true)) return ERROR_INVALID_ACL;
            continue;
        }
        default:
            if (appliesToObject(header->AceFlags) || children) return ERROR_INVALID_ACL;
            continue;
        }
    }
    return ERROR_SUCCESS;
}

// ERROR_SUCCESS when h is a real folder, ERROR_REPARSE_POINT_ENCOUNTERED for a junction, symlink
// or other reparse point, ERROR_DIRECTORY for a file.
DWORD checkRealFolder(HANDLE h) {
    FILE_BASIC_INFO basic{};
    if (!GetFileInformationByHandleEx(h, FileBasicInfo, &basic, sizeof(basic))) return GetLastError();
    if (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) return ERROR_REPARSE_POINT_ENCOUNTERED;
    if (!(basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return ERROR_DIRECTORY;
    return ERROR_SUCCESS;
}

// ---------------------------------------------------------------------------------------------
// Handle-relative folders (everything the installer does under Program Files and ProgramData)
//
// Standard users can create folders in ProgramData, and modify the data folder; a foreign
// Galactrex folder under either top could be theirs too. A path walked by name could be
// redirected by a junction swapped in between two calls, so every level is
// opened relative to the handle of its parent, the final name is never followed
// (FILE_OPEN_REPARSE_POINT), and every handle is held without FILE_SHARE_DELETE, so nobody can
// rename, delete or replace the object while it is open.

constexpr ACCESS_MASK kDirRead = FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES | READ_CONTROL | SYNCHRONIZE;
constexpr ACCESS_MASK kRemove = DELETE | FILE_LIST_DIRECTORY | FILE_TRAVERSE | FILE_READ_ATTRIBUTES |
                                FILE_WRITE_ATTRIBUTES | SYNCHRONIZE;
constexpr ULONG kHeldShare = FILE_SHARE_READ | FILE_SHARE_WRITE;
// NTFS paths cannot nest this deep under OpenMic's folders unless something loops.
constexpr int kMaxDepth = 64;

// Opens or creates name, one path component, inside the folder open in parent. disposition is
// FILE_OPEN or FILE_CREATE; sd (may be null) is the new object's descriptor. Win32 errors:
// ERROR_FILE_NOT_FOUND when missing, ERROR_ALREADY_EXISTS when FILE_CREATE collides.
DWORD openAt(HANDLE parent, const std::wstring& name, ACCESS_MASK access, ULONG disposition, ULONG options,
             PSECURITY_DESCRIPTOR sd, Handle& out) {
    if (name.empty() || name == L"." || name == L".." || name.find_first_of(L"\\/:") != std::wstring::npos)
        return ERROR_INVALID_NAME;
    if (name.size() > 255) return ERROR_FILENAME_EXCED_RANGE;
    UNICODE_STRING us{};
    us.Buffer = const_cast<wchar_t*>(name.c_str());
    us.Length = static_cast<USHORT>(name.size() * sizeof(wchar_t));
    us.MaximumLength = us.Length;
    OBJECT_ATTRIBUTES oa{};
    InitializeObjectAttributes(&oa, &us, OBJ_CASE_INSENSITIVE, parent, sd);
    IO_STATUS_BLOCK io{};
    HANDLE h = nullptr;
    const NTSTATUS st = NtCreateFile(&h, access | SYNCHRONIZE, &oa, &io, nullptr, FILE_ATTRIBUTE_NORMAL, kHeldShare,
                                     disposition, options | FILE_SYNCHRONOUS_IO_NONALERT | FILE_OPEN_REPARSE_POINT,
                                     nullptr, 0);
    if (st < 0) return RtlNtStatusToDosError(st);
    out = Handle(h);
    return ERROR_SUCCESS;
}

// The folder a path names, opened by path: only for the top of a tree (Program Files or
// ProgramData itself, which only administrators can change). Refuses a link or a file.
DWORD openTop(const std::wstring& path, Handle& out) {
    Handle h(CreateFileW(path.c_str(), kDirRead, kHeldShare, nullptr, OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (!h.valid()) return GetLastError();
    const DWORD e = checkRealFolder(h.h);
    if (e != ERROR_SUCCESS) return e;
    out = std::move(h);
    return ERROR_SUCCESS;
}

// Marks the object open in h for deletion and closes the handle, which deletes it (a folder must
// be empty by then: ERROR_DIR_NOT_EMPTY otherwise, and the handle stays open).
DWORD deleteHeld(Handle& h) {
    FILE_DISPOSITION_INFO dispose{TRUE};
    if (!SetFileInformationByHandle(h.h, FileDispositionInfo, &dispose, sizeof(dispose))) return GetLastError();
    h.reset();
    return ERROR_SUCCESS;
}

// Program Files files are read, written and deleted by name relative to the held handle of the
// program folder, like the data folder levels: never by path, never through a link.

DWORD writeAll(HANDLE f, std::span<const uint8_t> bytes) {
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD written = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, 1u << 20));
        if (!WriteFile(f, bytes.data() + done, want, &written, nullptr)) return GetLastError();
        done += written;
    }
    return ERROR_SUCCESS;
}

// Writes bytes into name inside the folder open in dir. sd given: a new file with that
// descriptor (FILE_CREATE, so nothing that appears at that name meanwhile is written through);
// null: the existing file, overwritten in place so it keeps its own (already checked) descriptor.
DWORD writeAt(HANDLE dir, const std::wstring& name, std::span<const uint8_t> bytes, PSECURITY_DESCRIPTOR sd) {
    Handle f;
    const DWORD e = openAt(dir, name, GENERIC_WRITE, sd ? FILE_CREATE : FILE_OVERWRITE, FILE_NON_DIRECTORY_FILE, sd, f);
    return e != ERROR_SUCCESS ? e : writeAll(f.h, bytes);
}

// A new file name inside dir that takes the folder's inheritable ACEs (a mic's .omic, which the
// signed-in user edits). FILE_CREATE: nothing already at that name is written through.
DWORD createInheritingAt(HANDLE dir, const std::wstring& name, std::span<const uint8_t> bytes) {
    Handle f;
    const DWORD e = openAt(dir, name, GENERIC_WRITE, FILE_CREATE, FILE_NON_DIRECTORY_FILE, nullptr, f);
    return e != ERROR_SUCCESS ? e : writeAll(f.h, bytes);
}

// writeAt over an existing file, retried for up to kServiceTimeoutMs while a process (audiodg
// after the stop) still has it mapped.
DWORD overwriteWhenFree(HANDLE dir, const std::wstring& name, std::span<const uint8_t> bytes) {
    const ULONGLONG deadline = GetTickCount64() + kServiceTimeoutMs;
    for (;;) {
        const DWORD e = writeAt(dir, name, bytes, nullptr);
        if (std::find(std::begin(kBusyErrors), std::end(kBusyErrors), e) == std::end(kBusyErrors) ||
            GetTickCount64() >= deadline)
            return e;
        Sleep(kBusyRetryMs);
    }
}

// The whole file name inside dir; ERROR_FILE_NOT_FOUND when it is not there.
DWORD readAt(HANDLE dir, const std::wstring& name, std::vector<uint8_t>& out) {
    out.clear();
    Handle f;
    const DWORD e = openAt(dir, name, GENERIC_READ, FILE_OPEN, FILE_NON_DIRECTORY_FILE, nullptr, f);
    return e != ERROR_SUCCESS ? e : readHandle(f.h, out);
}

// Deletes name inside dir (a link as a link); missing is success.
DWORD deleteAt(HANDLE dir, const std::wstring& name) {
    Handle f;
    const DWORD e = openAt(dir, name, DELETE, FILE_OPEN, 0, nullptr, f);
    if (absent(e)) return ERROR_SUCCESS;
    return e != ERROR_SUCCESS ? e : deleteHeld(f);
}

// The names in the folder open in dir, without "." and "..".
DWORD listNames(HANDLE dir, std::vector<std::wstring>& names) {
    names.clear();
    std::vector<uint64_t> buf(64 * 1024 / sizeof(uint64_t));  // FILE_FULL_DIR_INFO needs 8-byte alignment
    FILE_INFO_BY_HANDLE_CLASS cls = FileFullDirectoryRestartInfo;
    for (;;) {
        if (!GetFileInformationByHandleEx(dir, cls, buf.data(), static_cast<DWORD>(buf.size() * sizeof(uint64_t)))) {
            const DWORD e = GetLastError();
            return e == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : e;
        }
        cls = FileFullDirectoryInfo;
        const auto* p = reinterpret_cast<const uint8_t*>(buf.data());
        for (;;) {
            const auto* info = reinterpret_cast<const FILE_FULL_DIR_INFO*>(p);
            const std::wstring name(info->FileName, info->FileNameLength / sizeof(wchar_t));
            if (name != L"." && name != L"..") names.push_back(name);
            if (info->NextEntryOffset == 0) break;
            p += info->NextEntryOffset;
        }
    }
}

// Deletes the object open in h, named path, and everything below it. A junction or symlink is
// deleted as a link and never entered; every child is opened relative to its parent's handle and
// deleted through its own handle. h is closed on success. Missing children are fine (someone
// else may delete in the data folder meanwhile). On failure, failedAt names the object.
DWORD removeTreeAt(Handle& h, const std::wstring& path, std::wstring& failedAt, int depth = 0) {
    failedAt = path;
    if (depth > kMaxDepth) return ERROR_CANT_RESOLVE_FILENAME;
    FILE_BASIC_INFO basic{};
    if (!GetFileInformationByHandleEx(h.h, FileBasicInfo, &basic, sizeof(basic))) return GetLastError();
    const bool link = (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if ((basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !link) {
        std::vector<std::wstring> names;
        DWORD first = listNames(h.h, names);
        std::wstring firstAt = path;
        for (const std::wstring& name : names) {
            Handle child;
            const std::wstring childPath = path + L"\\" + name;
            std::wstring at = childPath;
            DWORD e = openAt(h.h, name, kRemove, FILE_OPEN, 0, nullptr, child);
            if (e == ERROR_SUCCESS) e = removeTreeAt(child, childPath, at, depth + 1);
            if (e != ERROR_SUCCESS && !absent(e) && first == ERROR_SUCCESS) {
                first = e;
                firstAt = at;
            }
        }
        if (first != ERROR_SUCCESS) {
            failedAt = firstAt;
            return first;
        }
    }
    if (basic.FileAttributes & FILE_ATTRIBUTE_READONLY) {
        // Attributes belong to the file, not to one of its names. A file with another name (a
        // hard link a user made to a file elsewhere) keeps them; only its name here could go, and
        // a read-only file refuses that, so it is left and reported.
        FILE_STANDARD_INFO standard{};
        if (!GetFileInformationByHandleEx(h.h, FileStandardInfo, &standard, sizeof(standard))) return GetLastError();
        if (standard.NumberOfLinks > 1) return ERROR_ACCESS_DENIED;
        // A read-only file refuses deletion; the attribute is cleared through the same handle.
        basic.FileAttributes &= ~static_cast<DWORD>(FILE_ATTRIBUTE_READONLY);
        if (basic.FileAttributes == 0) basic.FileAttributes = FILE_ATTRIBUTE_NORMAL;
        if (!SetFileInformationByHandle(h.h, FileBasicInfo, &basic, sizeof(basic))) return GetLastError();
    }
    // Deleting a name of a file with several names removes only that name.
    return deleteHeld(h);
}

// The last component of a path.
std::wstring leafOf(const std::wstring& path) {
    const size_t cut = path.rfind(L'\\');
    return cut == std::wstring::npos ? path : path.substr(cut + 1);
}

std::wstring joinedNames(const std::vector<std::wstring>& names) {
    std::wstring out;
    for (const std::wstring& n : names) out += (out.empty() ? L"" : L", ") + n;
    return out;
}

// The NT headers of a PE image at base, or nullptr when the first size bytes do not hold them.
const IMAGE_NT_HEADERS* ntHeaders(const uint8_t* base, size_t size) {
    if (size < sizeof(IMAGE_DOS_HEADER)) return nullptr;
    IMAGE_DOS_HEADER dos{};
    std::memcpy(&dos, base, sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0) return nullptr;
    const size_t at = static_cast<size_t>(dos.e_lfanew);
    if (at > size || size - at < sizeof(IMAGE_NT_HEADERS)) return nullptr;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + at);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR_MAGIC) return nullptr;
    return nt;
}

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
    // The buffer must be freed even when the call fails.
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, &CoTaskMemFree);
    if (FAILED(hr) || !path || path.get()[0] == L'\0') return {};
    return path.get();
}

// ---------------------------------------------------------------------------------------------
// The undo list

// Every change install() makes is recorded here before (or, when the change is atomic, right
// after) it is made, so a failure anywhere can undo exactly what this run did, newest first.
class Journal {
public:
    Journal() { steps_.reserve(64); }
    void add(std::wstring what, std::function<DWORD()> undo) { steps_.emplace_back(std::move(what), std::move(undo)); }
    void clear() { steps_.clear(); }
    // True when every undo succeeded; each failure is appended to detail.
    bool rollback(std::wstring& detail) {
        bool all = true;
        for (auto it = steps_.rbegin(); it != steps_.rend(); ++it) {
            DWORD e = ERROR_SUCCESS;
            try {
                e = it->second();
            } catch (const std::exception&) {
                e = ERROR_NOT_ENOUGH_MEMORY;
            }
            if (e != ERROR_SUCCESS) {
                all = false;
                detail += L"; could not undo: " + withError(it->first, e);
            }
        }
        steps_.clear();
        return all;
    }

private:
    std::vector<std::pair<std::wstring, std::function<DWORD()>>> steps_;
};

// ---------------------------------------------------------------------------------------------
// install()

// One folder level: Galactrex and OpenMic under Program Files; Galactrex, OpenMic and mics under
// ProgramData.
struct Level {
    std::wstring path;    // for messages only; never opened by path
    std::wstring name;    // opened relative to the level above
    const wchar_t* sddl;  // given at creation; an existing level keeps its own
    bool children;        // users create files in it, so inheritable grants are checked too
    std::shared_ptr<Handle> held;  // open for the whole run once found or created
    std::vector<Grant> grants;     // what sddl grants others: the most an existing level may
};

// The levels below one folder only administrators can change (Program Files, ProgramData).
struct Tree {
    InstallStep step;
    std::wstring top;
    bool trustedInstallerOwns;  // Program Files: TrustedInstaller is a trusted owner too
    std::shared_ptr<Handle> topHeld;
    std::vector<Level> levels;
};

// The ProgramData levels: Galactrex, OpenMic, mics.
Tree dataTree(const InstallPaths& p) {
    const std::wstring dataVendor = parentOf(p.dataDir);
    return {InstallStep::DataFolder, parentOf(dataVendor), false, {},
            {{dataVendor, leafOf(dataVendor), sys::kVendorDirSddl, false, {}, {}},
             {p.dataDir, leafOf(p.dataDir), sys::kDataDirSddl, true, {}, {}},
             {p.dataDir + L"\\" + common::kMicsSubdir, common::kMicsSubdir, sys::kDataDirSddl, true, {}, {}}}};
}

// The Program Files levels: Galactrex, OpenMic (TrustedInstaller may own an existing one).
Tree programTree(const InstallPaths& p) {
    const std::wstring programVendor = parentOf(p.programDir);
    return {InstallStep::ProgramFiles, parentOf(programVendor), true, {},
            {{programVendor, leafOf(programVendor), kProgramDirSddl, false, {}, {}},
             {p.programDir, leafOf(p.programDir), kProgramDirSddl, false, {}, {}}}};
}

// What install() and the mic calls share: opening, checking and creating the folder levels
// through held handles, and the undo list. fail and refuse record the failure in the caller's
// result and return false.
class TreeRun {
protected:
    explicit TreeRun(const InstallPaths& p) : p_(p) {}
    virtual ~TreeRun() = default;
    TreeRun(const TreeRun&) = delete;
    TreeRun& operator=(const TreeRun&) = delete;

    virtual bool fail(InstallStep step, DWORD error, std::wstring detail) = 0;
    // A folder level or file that already exists is not safe to use; nothing has been changed.
    virtual bool refuse(InstallStep step, DWORD error, std::wstring detail) = 0;

    // The descriptor this run gives what it creates. Production: owned by Administrators
    // whatever the token's default owner; the test seam drops the owner part (InstallPaths).
    const wchar_t* descriptor(const wchar_t* sddl) const {
        return p_.assignAdministratorsOwner ? sddl : sys::withoutAdminOwner(sddl);
    }

    // Administrators or SYSTEM (Ruling 81); under Program Files also TrustedInstaller, which owns
    // what Windows itself puts there. The test seam decides instead when set.
    bool ownerTrusted(const std::wstring& path, PSID owner, bool trustedInstaller) const {
        if (p_.trustedOwner) return p_.trustedOwner(path, owner);
        return administratorsOrSystem(owner) || (trustedInstaller && isTrustedInstaller(owner));
    }

    // Before anything is written: opens the top of the tree (Program Files or ProgramData) and
    // every level that already exists, each relative to the one above, and keeps them open. An
    // existing level must be a real folder (not a link or a file), owned by Administrators or
    // SYSTEM (or TrustedInstaller under Program Files), and must let nobody else change it beyond
    // what its own descriptor grants: nothing for both Galactrex folders and the program folder;
    // kDataDirSddl's signed-in-users modify for OpenMic and mics under ProgramData, to the folder
    // and to what is later made in it. Anything else is refused before any change (exit 10):
    // OpenMic never installs under a folder standard users can change. Existing levels are used
    // as they are and never re-ACLed.
    bool openTree(Tree& t) {
        step_ = t.step;
        DWORD e = ERROR_SUCCESS;
        for (Level& level : t.levels)
            if ((e = grantsOf(level.sddl, level.grants)) != ERROR_SUCCESS)
                return fail(step_, e, withError(L"cannot read the descriptor for " + level.path, e));
        auto top = std::make_shared<Handle>();
        e = openTop(t.top, *top);
        if (e == ERROR_REPARSE_POINT_ENCOUNTERED || e == ERROR_DIRECTORY)
            return refuse(t.step, e, t.top + L" is not a real folder; refusing to write through it");
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot open " + t.top, e));
        t.topHeld = top;
        const Handle* parent = t.topHeld.get();
        for (Level& level : t.levels) {
            auto h = std::make_shared<Handle>();
            e = openAt(parent->h, level.name, kDirRead, FILE_OPEN, 0, nullptr, *h);
            if (absent(e)) break;  // this level and those below it are created by createTree()
            if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot open " + level.path, e));
            if (!checkLevel(t, level, *h, true)) return false;
            level.held = h;
            parent = h.get();
        }
        return true;
    }

    // The checks an existing level must pass. preflight: refusing still means nothing changed.
    bool checkLevel(const Tree& t, const Level& level, const Handle& h, bool preflight) {
        DWORD e = checkRealFolder(h.h);
        std::wstring why;
        const bool usersMayChange = std::any_of(level.grants.begin(), level.grants.end(),
                                                [](const Grant& g) { return (g.mask & kChange) != 0; });
        if (e == ERROR_REPARSE_POINT_ENCOUNTERED)
            why = level.path + L" is a junction or symlink; refusing to write through it";
        else if (e == ERROR_DIRECTORY)
            why = level.path + L" is a file, not a folder";
        else if (e != ERROR_SUCCESS)
            return fail(t.step, e, withError(L"cannot read " + level.path, e));
        else if ((e = checkOwner(h.h, [&](PSID o) { return ownerTrusted(level.path, o, t.trustedInstallerOwns); })) !=
                 ERROR_SUCCESS)
            why = withError(level.path + (t.trustedInstallerOwns
                                              ? L" is not owned by Administrators, SYSTEM or TrustedInstaller"
                                              : L" is not owned by Administrators or SYSTEM") +
                                L"; refusing to use it",
                            e);
        else if ((e = checkOnlyTrustedWrite(h.h, level.grants, level.children)) != ERROR_SUCCESS)
            why = withError(usersMayChange
                                ? level.path + L" lets other accounts change it beyond OpenMic's data folder ACL; refusing to use it"
                                : level.path + L" lets standard users write to it; refusing to install under a folder they can change",
                            e);
        if (why.empty()) return true;
        return preflight ? refuse(t.step, e, why) : fail(t.step, e, why);
    }

    // Creates the levels openTree() did not find, each relative to the held handle of the one
    // above, with its descriptor (owner included) set at creation. A level that appeared since
    // then gets the same checks.
    bool createTree(Tree& t) {
        step_ = t.step;
        const Handle* parent = t.topHeld.get();
        for (Level& level : t.levels) {
            if (level.held) {
                parent = level.held.get();
                continue;
            }
            const sys::SecurityDescriptor sd(descriptor(level.sddl));
            if (!sd.valid()) {
                const DWORD e = GetLastError();
                return fail(step_, e, withError(L"cannot build the descriptor for " + level.path, e));
            }
            auto h = std::make_shared<Handle>();
            DWORD e = openAt(parent->h, level.name, kDirRead | DELETE, FILE_CREATE, FILE_DIRECTORY_FILE, sd.get(), *h);
            if (e == ERROR_ALREADY_EXISTS) {
                e = openAt(parent->h, level.name, kDirRead, FILE_OPEN, 0, nullptr, *h);
                if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot open " + level.path, e));
                if (!checkLevel(t, level, *h, false)) return false;
            } else if (e != ERROR_SUCCESS) {
                return fail(step_, e, withError(L"cannot create " + level.path, e));
            } else {
                // Users may add files in a fresh OpenMic or mics data folder at once (the ACL lets
                // them); one that does makes this undo fail and the run report exit 7. Nothing is
                // followed or overwritten, so that is untidy, not a way in.
                journal_.add(L"remove " + level.path, [h] { return deleteHeld(*h); });
            }
            level.held = h;
            parent = h.get();
        }
        return true;
    }

    const InstallPaths& p_;
    Journal journal_;
    InstallStep step_ = InstallStep::Check;
};

class Installer final : public TreeRun {
public:
    Installer(IRegistry& hklm, IRegistry& hkcu, IServiceControl& services, const InstallPaths& p)
        : TreeRun(p), hklm_(hklm), hkcu_(hkcu), services_(services) {}

    InstallResult run() {
        try {
            // Nothing is changed until all of these pass.
            if (!check() || !openTree(program_) || !checkProgramFiles() || !openTree(data_)) return r_;
            step_ = InstallStep::Check;
            const Snapshot before = take(hklm_, hkcu_, p_.snapshotScope);
            if (programFiles(before) && registry() && createTree(data_) && uninstallEntry() && dll()) {
                r_.ok = true;
                r_.failedStep = InstallStep::None;
                r_.error = ERROR_SUCCESS;
                r_.rolledBack = false;
                return r_;
            }
        } catch (const std::exception&) {
            fail(step_, ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
        }
        if (r_.kept) {
            r_.rolledBack = false;
        } else {
            r_.rolledBack = journal_.rollback(r_.detail);
            if (audioDown_) {
                r_.audioStopped = true;
                r_.detail += L"; Windows Audio did not start again: " + joinedNames(audioNotStarted_);
            } else if (!audioNotStarted_.empty()) {
                r_.detail += L"; these services did not start again: " + joinedNames(audioNotStarted_);
            }
        }
        return r_;
    }

private:
    bool fail(InstallStep step, DWORD error, std::wstring detail) override {
        r_.ok = false;
        r_.failedStep = step;
        r_.error = error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
        r_.detail = std::move(detail);
        return false;
    }

    bool refuse(InstallStep step, DWORD error, std::wstring detail) override {
        r_.refusedFolder = true;
        return fail(step, error, std::move(detail));
    }

    std::wstring programFile(const wchar_t* name) const { return p_.programDir + L"\\" + name; }

    bool check() {
        step_ = InstallStep::Check;
        if (p_.programDir.empty() || p_.dataDir.empty())
            return fail(step_, ERROR_PATH_NOT_FOUND, L"the program, data or source location could not be found");
        // Install creates the folder and its parent; the grandparent (Program Files, ProgramData)
        // must already be there.
        for (const std::wstring* dir : {&p_.programDir, &p_.dataDir})
            if (parentOf(parentOf(*dir)).empty())
                return fail(step_, ERROR_BAD_PATHNAME, L"not a folder two levels below an existing one: " + *dir);
        if (p_.dllBytes.empty()) return fail(step_, ERROR_INVALID_DATA, L"there is no OpenMicApo.dll to install");
        if (p_.exeBytes.empty()) return fail(step_, ERROR_INVALID_DATA, L"there is no OpenMic.exe to install");
        program_ = programTree(p_);
        data_ = dataTree(p_);
        const DWORD e = grantsOf(kProgramFileSddl, fileGrants_);
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot read the program file descriptor", e));
        return true;
    }

    std::shared_ptr<Handle> programDirHeld() const { return program_.levels.back().held; }

    // Before anything is written: an OpenMic.exe or OpenMicApo.dll already in the program folder
    // is kept or overwritten in place (keeping its descriptor), so it must be a plain file owned
    // by a trusted owner that only administrators may change. A user-writable DLL would let a
    // standard user replace what audiodg loads; a user-writable exe, what Apps & Features runs
    // elevated.
    bool checkProgramFiles() {
        const std::shared_ptr<Handle> dir = programDirHeld();
        if (!dir) return true;  // created by this run
        for (const wchar_t* name : {kExeName, kDllName}) {
            const std::wstring path = programFile(name);
            Handle f;
            DWORD e = openAt(dir->h, name, READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_OPEN, 0, nullptr, f);
            if (absent(e)) continue;
            if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot open " + path, e));
            FILE_BASIC_INFO basic{};
            if (!GetFileInformationByHandleEx(f.h, FileBasicInfo, &basic, sizeof(basic))) {
                e = GetLastError();
                return fail(step_, e, withError(L"cannot read " + path, e));
            }
            if (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
                return refuse(step_, ERROR_REPARSE_POINT_ENCOUNTERED, path + L" is a link; refusing to write through it");
            if (basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                return refuse(step_, ERROR_DIRECTORY, path + L" is a folder, not a file");
            if ((e = checkOwner(f.h, [&](PSID o) { return ownerTrusted(path, o, true); })) != ERROR_SUCCESS)
                return refuse(step_, e, withError(path + L" is not owned by Administrators, SYSTEM or TrustedInstaller; refusing to use it", e));
            if ((e = checkOnlyTrustedWrite(f.h, fileGrants_, false)) != ERROR_SUCCESS)
                return refuse(step_, e, withError(path + L" lets standard users change it; refusing to use it", e));
        }
        return true;
    }

    // Writes bytes to name in the program folder unless it already holds exactly them; the undo
    // restores what was there. A new file gets kProgramFileSddl; an existing one (checked by
    // checkProgramFiles) is overwritten in place. differs (when given) says whether an existing,
    // different file is being overwritten, and beforeOverwrite runs right before that overwrite
    // (false stops the write).
    bool placeFile(const wchar_t* fileName, std::span<const uint8_t> bytes, bool* differs = nullptr,
                   const std::function<bool()>& beforeOverwrite = {}) {
        const std::shared_ptr<Handle> dir = programDirHeld();
        const std::wstring name = fileName;
        const std::wstring path = programFile(fileName);
        std::vector<uint8_t> old;
        DWORD e = readAt(dir->h, name, old);
        const bool existed = e == ERROR_SUCCESS;
        if (!existed && !absent(e)) return fail(step_, e, withError(L"cannot read " + path, e));
        if (existed && std::equal(old.begin(), old.end(), bytes.begin(), bytes.end())) return true;
        if (differs) *differs = existed;
        if (existed && beforeOverwrite && !beforeOverwrite()) return false;
        if (existed) {
            journal_.add(L"restore " + path,
                         [dir, name, old = std::move(old)] { return overwriteWhenFree(dir->h, name, old); });
            e = overwriteWhenFree(dir->h, name, bytes);
        } else {
            journal_.add(L"delete " + path, [dir, name] { return deleteAt(dir->h, name); });
            const sys::SecurityDescriptor sd(descriptor(kProgramFileSddl));
            e = sd.valid() ? writeAt(dir->h, name, bytes, sd.get()) : GetLastError();
        }
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot write " + path, e));
        return true;
    }

    bool programFiles(const Snapshot& before) {
        return createTree(program_) && snapshotFile(before) && placeFile(kExeName, p_.exeBytes);
    }

    // install.snap, in the program folder that only administrators can write. A readable one from
    // an earlier install describes the machine before OpenMic ever came (a snapshot taken now
    // would already contain OpenMic), so it is kept, but only when it is a plain file owned by a
    // trusted owner that nobody else may change. Anything else at that name is deleted through
    // the handle that was checked and a new file is written with kInstallSnapshotSddl.
    bool snapshotFile(const Snapshot& before) {
        const std::shared_ptr<Handle> dir = programDirHeld();
        const std::wstring name = kInstallSnapshotName;
        const std::wstring snap = programFile(kInstallSnapshotName);
        std::optional<std::vector<uint8_t>> restore;  // a trusted file this run replaces
        {
            Handle f;
            DWORD e = openAt(dir->h, name, GENERIC_READ | DELETE | READ_CONTROL, FILE_OPEN, 0, nullptr, f);
            if (e != ERROR_SUCCESS && !absent(e)) return fail(step_, e, withError(L"cannot open " + snap, e));
            if (e == ERROR_SUCCESS) {
                FILE_BASIC_INFO basic{};
                if (!GetFileInformationByHandleEx(f.h, FileBasicInfo, &basic, sizeof(basic))) {
                    e = GetLastError();
                    return fail(step_, e, withError(L"cannot read " + snap, e));
                }
                const bool plain = !(basic.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
                if (plain && checkOwner(f.h, [&](PSID o) { return ownerTrusted(snap, o, true); }) == ERROR_SUCCESS &&
                    checkOnlyTrustedWrite(f.h, {}, false) == ERROR_SUCCESS) {
                    std::vector<uint8_t> old;
                    e = readHandle(f.h, old);
                    if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot read " + snap, e));
                    const std::string_view text(reinterpret_cast<const char*>(old.data()), old.size());
                    if (decode(text)) return true;
                    restore = std::move(old);
                }
                // An untrusted object is not restored by a rollback: putting its bytes back under
                // the admin-only descriptor would make them trusted.
                e = deleteHeld(f);
                if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot delete " + snap, e));
            }
        }
        const wchar_t* sddl = descriptor(kInstallSnapshotSddl);
        journal_.add(restore ? L"restore " + snap : L"delete " + snap, [dir, name, restore, sddl] {
            const DWORD e = deleteAt(dir->h, name);
            if (e != ERROR_SUCCESS || !restore) return e;
            const sys::SecurityDescriptor sd(sddl);
            return sd.valid() ? writeAt(dir->h, name, *restore, sd.get()) : GetLastError();
        });
        const std::optional<std::string> bytes = encode(before);
        if (!bytes) return fail(step_, ERROR_NOT_ENOUGH_MEMORY, L"cannot encode the snapshot");
        const sys::SecurityDescriptor sd(sddl);
        if (!sd.valid()) {
            const DWORD e = GetLastError();
            return fail(step_, e, withError(L"cannot build the descriptor for " + snap, e));
        }
        const DWORD e = writeAt(dir->h, name,
                                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(bytes->data()), bytes->size()),
                                sd.get());
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot write " + snap, e));
        return true;
    }

    // Creates key (and missing parents); the undo deletes the topmost key this created.
    bool ensureKey(const std::wstring& key) {
        std::optional<std::wstring> created;
        for (size_t cut = key.find(L'\\');; cut = key.find(L'\\', cut + 1)) {
            const std::wstring prefix = key.substr(0, cut);
            hklm_.valueNames(prefix);
            const DWORD e = GetLastError();
            if (e == ERROR_FILE_NOT_FOUND) {
                created = prefix;
                break;
            }
            if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot read HKLM\\" + prefix, e));
            if (cut == std::wstring::npos) break;
        }
        if (!created) return true;
        // Recorded first: a create that fails half way may still have made some parents.
        journal_.add(L"delete HKLM\\" + *created, [this, k = *created] {
            const bool ok = hklm_.deleteTree(k);
            const DWORD e = GetLastError();
            return ok || e == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : e;
        });
        if (!hklm_.createKey(key)) {
            const DWORD e = GetLastError();
            return fail(step_, e, withError(L"cannot create HKLM\\" + key, e));
        }
        return true;
    }

    // Sets the value unless it already holds exactly this; the undo restores or deletes it.
    bool setValue(const std::wstring& key, const std::wstring& name, const RegValue& v) {
        const std::optional<RegValue> old = hklm_.get(key, name);
        DWORD e = GetLastError();
        if (!old && e != ERROR_FILE_NOT_FOUND)
            return fail(step_, e, withError(L"cannot read HKLM\\" + key + L" \"" + name + L"\"", e));
        if (old && *old == v) return true;
        journal_.add(L"restore HKLM\\" + key + L" \"" + name + L"\"", [this, key, name, old] {
            const bool ok = old ? hklm_.set(key, name, *old) : hklm_.del(key, name);
            const DWORD err = GetLastError();
            return ok || (!old && err == ERROR_FILE_NOT_FOUND) ? ERROR_SUCCESS : err;
        });
        if (!hklm_.set(key, name, v)) {
            e = GetLastError();
            return fail(step_, e, withError(L"cannot write HKLM\\" + key + L" \"" + name + L"\"", e));
        }
        return true;
    }

    bool registry() {
        step_ = InstallStep::Registry;
        const std::wstring dllPath = programFile(kDllName);
        const std::wstring apoInterface = braced(__uuidof(IAudioProcessingObject));
        for (const Role& role : kRoles) {
            const std::wstring id = braced(role.id);
            if (id.empty() || apoInterface.empty()) return fail(step_, ERROR_INVALID_DATA, L"cannot format a GUID");
            const std::wstring cls = kClsidRoot + id;
            const std::wstring server = cls + L"\\InprocServer32";
            if (!ensureKey(server) || !setValue(cls, L"", sz(role.name)) || !setValue(server, L"", sz(dllPath)) ||
                !setValue(server, L"ThreadingModel", sz(L"Both")))
                return false;
            // Value names as in spike/install.ps1 (and Windows' own APOs).
            const std::wstring apo = kApoRoot + id;
            if (!ensureKey(apo) || !setValue(apo, L"FriendlyName", sz(role.name)) ||
                !setValue(apo, L"Copyright", sz(kPublisher)) || !setValue(apo, L"APOInterface0", sz(apoInterface)) ||
                !setValue(apo, L"MajorVersion", dword(1)) || !setValue(apo, L"MinorVersion", dword(0)) ||
                !setValue(apo, L"Flags", dword(kApoFlags)) || !setValue(apo, L"MinInputConnections", dword(1)) ||
                !setValue(apo, L"MaxInputConnections", dword(1)) || !setValue(apo, L"MinOutputConnections", dword(1)) ||
                !setValue(apo, L"MaxOutputConnections", dword(1)) || !setValue(apo, L"MaxInstances", dword(0xFFFFFFFF)) ||
                !setValue(apo, L"NumAPOInterfaces", dword(1)))
                return false;
        }
        return true;
    }

    bool uninstallEntry() {
        step_ = InstallStep::UninstallEntry;
        const uint64_t kb = (static_cast<uint64_t>(p_.exeBytes.size()) + p_.dllBytes.size() + 1023) / 1024;
        return ensureKey(kUninstallKey) && setValue(kUninstallKey, L"DisplayName", sz(kDisplayName)) &&
               setValue(kUninstallKey, L"Publisher", sz(kPublisher)) &&
               setValue(kUninstallKey, L"UninstallString", sz(L"\"" + programFile(kExeName) + L"\" --uninstall")) &&
               setValue(kUninstallKey, L"EstimatedSize", dword(static_cast<DWORD>(std::min<uint64_t>(kb, MAXDWORD)))) &&
               setValue(kUninstallKey, L"NoModify", dword(1)) && setValue(kUninstallKey, L"NoRepair", dword(1));
    }

    // Last, because replacing a DLL that differs means stopping Windows Audio: audiodg may have
    // it loaded. Every other step is already done, so audio is down only for the swap itself.
    bool dll() {
        step_ = InstallStep::Dll;
        auto stopped = std::make_shared<std::vector<std::wstring>>();
        bool audioStopped = false;
        const auto stopAudio = [&] {
            // Recorded first, so a stop that fails half way still starts what went down.
            // Audio that stays down is reported through audioStopped, not as a change left in
            // place: the files and keys are still all undone.
            journal_.add(L"start Windows Audio", [this, stopped] {
                std::vector<std::wstring> notStarted;
                const bool ok = services_.startAudio(*stopped, notStarted);
                if (!ok && notStarted.empty()) notStarted.push_back(withError(L"Windows Audio", GetLastError()));
                audioDown_ = !ok;
                audioNotStarted_ = std::move(notStarted);
                return static_cast<DWORD>(ERROR_SUCCESS);
            });
            audioStopped = true;
            if (services_.stopAudio(*stopped)) return true;
            const DWORD e = GetLastError();
            return fail(InstallStep::Audio, e, withError(L"Windows Audio did not stop, so the DLL was not replaced", e));
        };
        bool replaced = false;
        if (!placeFile(kDllName, p_.dllBytes, &replaced, stopAudio)) return false;
        if (!audioStopped) return true;
        std::vector<std::wstring> notStarted;
        if (!services_.startAudio(*stopped, notStarted)) {
            // The new install is complete; undoing it would need audio stopped again. Keep it and
            // say plainly that audio is down.
            const DWORD e = GetLastError();
            r_.kept = true;
            r_.audioStopped = true;
            journal_.clear();
            return fail(InstallStep::Audio, e == ERROR_SUCCESS ? ERROR_SERVICE_NOT_ACTIVE : e,
                        L"OpenMic is installed, but Windows Audio did not start again: " + joinedNames(notStarted));
        }
        r_.restartedAudio = replaced;
        // Audio is back; a service that sat on top of it and did not come back is worth knowing.
        if (!notStarted.empty()) r_.detail = L"These services did not start again: " + joinedNames(notStarted);
        return true;
    }

    IRegistry& hklm_;
    IRegistry& hkcu_;
    IServiceControl& services_;
    InstallResult r_;
    Tree program_;  // Program Files: Galactrex, OpenMic
    Tree data_;     // ProgramData: Galactrex, OpenMic, mics
    std::vector<Grant> fileGrants_;  // what kProgramFileSddl grants others
    bool audioDown_ = false;
    std::vector<std::wstring> audioNotStarted_;
};

}  // namespace

DWORD readModuleFile(HMODULE module, const std::wstring& path, ModuleFile& out) {
    out.bytes.clear();
    out.handle.reset();
    if (!module || path.empty()) return ERROR_INVALID_PARAMETER;
    // No write or delete sharing: from here until out is destroyed the file cannot be changed,
    // renamed or replaced, so the bytes read below are the bytes that were checked.
    Handle file(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                            nullptr));
    if (!file.valid()) return GetLastError();
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(file.h, &size)) return GetLastError();
    if (size.QuadPart <= 0) return ERROR_BAD_EXE_FORMAT;
    if (static_cast<uint64_t>(size.QuadPart) > kMaxFileBytes) return ERROR_FILE_TOO_LARGE;
    const Handle mapping(CreateFileMappingW(file.h, nullptr, PAGE_READONLY, 0, 0, nullptr));
    if (!mapping.valid()) return GetLastError();
    const std::unique_ptr<void, decltype(&UnmapViewOfFile)> view(MapViewOfFile(mapping.h, FILE_MAP_READ, 0, 0, 0),
                                                                 &UnmapViewOfFile);
    if (!view) return GetLastError();
    // Identity: the memory manager compares the module's image section with this file. A path
    // swapped after UAC consent, or a byte-identical copy, is a different file. Not declared in
    // the SDK headers; looked up at run time and failing closed when missing.
    using AreMappedFilesTheSame = LONG(NTAPI*)(PVOID image, PVOID file);
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    const FARPROC proc = ntdll ? GetProcAddress(ntdll, "NtAreMappedFilesTheSame") : nullptr;
    if (!proc) return ERROR_PROC_NOT_FOUND;
    const auto same = reinterpret_cast<AreMappedFilesTheSame>(reinterpret_cast<void*>(proc));
    if (same(module, view.get()) != 0) return ERROR_NOT_SAME_OBJECT;
    // And the header the loader used must be the header on disk. Authenticode verification of
    // these bytes joins this check when OpenMic builds are signed.
    const auto* loaded = ntHeaders(reinterpret_cast<const uint8_t*>(module), 4096);
    const auto* onDisk = ntHeaders(static_cast<const uint8_t*>(view.get()), static_cast<size_t>(size.QuadPart));
    if (!loaded || !onDisk || loaded->FileHeader.TimeDateStamp != onDisk->FileHeader.TimeDateStamp ||
        loaded->OptionalHeader.SizeOfImage != onDisk->OptionalHeader.SizeOfImage ||
        loaded->OptionalHeader.CheckSum != onDisk->OptionalHeader.CheckSum)
        return ERROR_BAD_EXE_FORMAT;
    std::vector<uint8_t> bytes;
    const DWORD e = readHandle(file.h, bytes);
    if (e != ERROR_SUCCESS) return e;
    out.bytes = std::move(bytes);
    out.handle.reset(std::exchange(file.h, INVALID_HANDLE_VALUE));
    return ERROR_SUCCESS;
}

DWORD readModuleFile(HMODULE module, ModuleFile& out) {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(module, path.data(), static_cast<DWORD>(path.size()));
        if (n == 0) return GetLastError();
        if (n < path.size()) {
            path.resize(n);
            break;
        }
        if (path.size() >= 32768) return ERROR_FILENAME_EXCED_RANGE;
        path.resize(path.size() * 2);
    }
    return readModuleFile(module, path, out);
}

bool administratorsOrSystem(PSID sid) {
    return sid && (IsWellKnownSid(sid, WinBuiltinAdministratorsSid) || IsWellKnownSid(sid, WinLocalSystemSid));
}

InstallPaths realInstallPaths(std::span<const uint8_t> exeBytes, std::span<const uint8_t> dllBytes) {
    InstallPaths p;
    // Program Files gets the same Galactrex\OpenMic layout as ProgramData, so defaultScope()'s
    // %ProgramFiles%\Galactrex covers it.
    const std::wstring programFiles = knownFolder(FOLDERID_ProgramFiles);
    if (!programFiles.empty()) p.programDir = programFiles + L"\\" + common::kDataSubdir;
    p.dataDir = sys::dataDir();
    p.exeBytes = exeBytes;
    p.dllBytes = dllBytes;
    p.snapshotScope = defaultScope();
    const std::wstring programs = knownFolder(FOLDERID_CommonPrograms), desktop = knownFolder(FOLDERID_PublicDesktop);
    if (!programs.empty()) p.startMenuLink = programs + L"\\OpenMic.lnk";
    if (!desktop.empty()) p.desktopLink = desktop + L"\\OpenMic.lnk";
    return p;
}

InstallResult install(IRegistry& hklm, IRegistry& hkcu, IServiceControl& services, const InstallPaths& paths) {
    return Installer(hklm, hkcu, services, paths).run();
}

namespace {

// Removes top\names[0]\...\names[last] (and everything below it), with every level opened
// relative to the one above (see "Handle-relative folders"). The levels above the last must be
// real folders: one that is a link or a file is not OpenMic's and is left alone and reported.
// The last is deleted as a link when it is one. dropVendor: names[0] (Galactrex) goes too when
// that leaves it empty.
template <typename Note>
void removeChain(const std::wstring& top, const std::vector<std::wstring>& names, bool dropVendor, Note& note) {
    Handle topHeld;
    DWORD e = openTop(top, topHeld);
    if (absent(e)) return;
    if (e != ERROR_SUCCESS) return note(e, L"cannot open " + top + L"; left alone");
    std::vector<Handle> chain;
    chain.reserve(names.size());  // parent points into it
    const Handle* parent = &topHeld;
    std::wstring path = top;
    bool mayDropVendor = dropVendor;
    for (size_t i = 0; i + 1 < names.size(); ++i) {
        path += L"\\" + names[i];
        Handle h;
        const bool wantDelete = i == 0 && dropVendor;
        e = openAt(parent->h, names[i], kDirRead | (wantDelete ? DELETE : 0), FILE_OPEN, 0, nullptr, h);
        if (wantDelete && e == ERROR_ACCESS_DENIED) {
            // Another product's folder that administrators may not delete: only what is inside goes.
            mayDropVendor = false;
            e = openAt(parent->h, names[i], kDirRead, FILE_OPEN, 0, nullptr, h);
        }
        if (absent(e)) return;
        if (e != ERROR_SUCCESS) return note(e, L"cannot open " + path);
        e = checkRealFolder(h.h);
        if (e != ERROR_SUCCESS) return note(e, path + L" is not a real folder; left alone");
        chain.push_back(std::move(h));
        parent = &chain.back();
    }
    path += L"\\" + names.back();
    {
        Handle target;
        std::wstring failedAt = path;
        e = openAt(parent->h, names.back(), kRemove, FILE_OPEN, 0, nullptr, target);
        if (e == ERROR_SUCCESS) e = removeTreeAt(target, path, failedAt);
        if (e != ERROR_SUCCESS && !absent(e)) note(e, L"cannot delete " + failedAt);
    }  // closed here, so the levels above can be empty below
    if (!mayDropVendor || chain.empty()) return;
    while (chain.size() > 1) chain.pop_back();
    e = deleteHeld(chain.front());
    if (e != ERROR_SUCCESS && e != ERROR_DIR_NOT_EMPTY) note(e, L"cannot delete " + top + L"\\" + names.front());
}

// removeChain, retried for up to kServiceTimeoutMs while a file in it is still mapped or open
// (audiodg or an OpenMic.exe that is exiting). Every problem of the last attempt is noted.
template <typename Note>
void removeChainWhenFree(const std::wstring& top, const std::vector<std::wstring>& names, bool dropVendor, Note& note) {
    const ULONGLONG deadline = GetTickCount64() + kServiceTimeoutMs;
    for (;;) {
        std::vector<std::pair<DWORD, std::wstring>> problems;
        const auto collect = [&](DWORD e, const std::wstring& what) { problems.emplace_back(e, what); };
        removeChain(top, names, dropVendor, collect);
        // A mapped image refuses deletion with STATUS_CANNOT_DELETE, which Win32 reports as
        // ERROR_ACCESS_DENIED.
        const bool busy = std::any_of(problems.begin(), problems.end(), [](const auto& p) {
            return p.first == ERROR_ACCESS_DENIED ||
                   std::find(std::begin(kBusyErrors), std::end(kBusyErrors), p.first) != std::end(kBusyErrors);
        });
        if (problems.empty() || !busy || GetTickCount64() >= deadline) {
            for (const auto& [e, what] : problems) note(e, what);
            return;
        }
        Sleep(kBusyRetryMs);
    }
}

// The program folder's location as removeChain takes it: the top (Program Files) and the names
// below it. False when paths.programDir is not two levels below a folder.
bool programChain(const InstallPaths& paths, std::wstring& top, std::vector<std::wstring>& names) {
    top = parentOf(parentOf(paths.programDir));
    names = {leafOf(parentOf(paths.programDir)), leafOf(paths.programDir)};
    return !top.empty();
}

// Everything install() made except the program folder itself, in install()'s reverse: the DLL,
// the Apps & Features entry, the data folder (and its parent when left empty), both CLSIDs'
// CLSID and AudioProcessingObjects keys. waitForDll: retry the DLL while audiodg still maps it.
template <typename Note>
void removeMachineParts(IRegistry& hklm, const InstallPaths& paths, bool waitForDll, Note& note) {
    const auto dropKey = [&](const std::wstring& key) {
        if (hklm.deleteTree(key)) return;
        const DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND) note(e, L"cannot delete HKLM\\" + key);
    };
    std::wstring programTop;
    std::vector<std::wstring> program;
    const bool havePaths = programChain(paths, programTop, program) && !parentOf(parentOf(paths.dataDir)).empty();
    if (!havePaths) note(ERROR_PATH_NOT_FOUND, L"the program or data folder could not be found");
    if (havePaths) {
        const std::vector<std::wstring> dll{program[0], program[1], kDllName};
        if (waitForDll)
            removeChainWhenFree(programTop, dll, false, note);
        else
            removeChain(programTop, dll, false, note);
    }
    dropKey(kUninstallKey);
    if (havePaths)
        removeChain(parentOf(parentOf(paths.dataDir)), {leafOf(parentOf(paths.dataDir)), leafOf(paths.dataDir)}, true, note);
    for (const Role& role : kRoles) {
        const std::wstring id = braced(role.id);
        if (id.empty()) {
            note(ERROR_INVALID_DATA, L"cannot format a GUID");
            continue;
        }
        dropKey(kApoRoot + id);
        dropKey(kClsidRoot + id);
    }
}

// Collects notes into an UninstallCoreResult: the first failure, then every other one.
struct CoreNotes {
    UninstallCoreResult& u;
    void operator()(DWORD e, const std::wstring& what) const {
        if (e == ERROR_SUCCESS) return;
        if (u.ok) {
            u.ok = false;
            u.error = e;
            u.detail = withError(what, e);
        } else {
            u.detail += L"; " + withError(what, e);
        }
    }
};

}  // namespace

UninstallCoreResult uninstallCore(IRegistry& hklm, const InstallPaths& paths) {
    UninstallCoreResult u;
    u.ok = true;
    CoreNotes note{u};
    try {
        removeMachineParts(hklm, paths, false, note);
        std::wstring top;
        std::vector<std::wstring> program;
        if (programChain(paths, top, program)) removeChain(top, program, true, note);
    } catch (const std::exception&) {
        note(ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
    }
    return u;
}

UninstallCoreResult removeProgramFolder(const InstallPaths& paths) {
    UninstallCoreResult u;
    u.ok = true;
    CoreNotes note{u};
    try {
        std::wstring top;
        std::vector<std::wstring> program;
        if (programChain(paths, top, program))
            removeChainWhenFree(top, program, true, note);
        else
            note(ERROR_PATH_NOT_FOUND, L"the program folder could not be found");
    } catch (const std::exception&) {
        note(ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
    }
    return u;
}

ExitCode exitCodeFor(const InstallResult& r) {
    if (r.ok) return ExitCode::Ok;
    if (r.refusedFolder) return ExitCode::UnsafeFolder;
    if (r.kept) return ExitCode::AudioNotRestarted;
    // A change left in place outranks audio: the detail names both.
    if (!r.rolledBack) return ExitCode::InstallFailedDirty;
    return r.audioStopped ? ExitCode::InstallFailedAudioDown : ExitCode::InstallFailed;
}


// ---------------------------------------------------------------------------------------------
// addMic, removeMic, micsNeedingReapply

namespace {

// PKEY_SFX_ProcessingModes_Supported_For_Streaming, spelled as FxProperties names its values.
constexpr wchar_t kModesValueName[] = L"{d3993a3f-99c2-4402-b5ec-a92a0367664b},5";
// The recipe values, in the order a mic run reads and writes them.
constexpr const wchar_t* kRecipe[] = {common::kFxLfxValueName, common::kFxSfxValueName, kModesValueName};
constexpr size_t kRecipeCount = std::size(kRecipe);
constexpr size_t kModesIndex = 2;
// Default, Communications and Speech (ksmedia.h AUDIO_SIGNALPROCESSINGMODE_*).
constexpr const wchar_t* kOurModes[] = {L"{C18E2F7E-933D-4965-B7D1-1EEF228D2AF3}", L"{98951333-B9CD-48B1-A0A3-FF40682D73F7}",
                                        L"{FC1CFC9B-B9D6-4CFA-B5E0-4BB2166878B2}"};

RegValue ourModes() {
    std::wstring list;
    for (const wchar_t* mode : kOurModes) list += std::wstring(mode) + L'\0';
    list += L'\0';
    const auto* p = reinterpret_cast<const uint8_t*>(list.data());
    return {REG_MULTI_SZ, std::vector<uint8_t>(p, p + list.size() * sizeof(wchar_t))};
}

// What OpenMic writes to recipe value i.
RegValue ourValue(size_t i) {
    if (i == kModesIndex) return ourModes();
    return sz(braced(i == 0 ? common::CLSID_OpenMicLfx : common::CLSID_OpenMicSfx));
}

// A slot holds OpenMic's when it is a REG_SZ naming either OpenMic CLSID (trailing NULs and case
// ignored, as endpoints.h classifies); the mode list, when it is byte for byte the one OpenMic
// writes.
bool holdsOurs(size_t i, const std::optional<RegValue>& v) {
    if (!v) return false;
    if (i == kModesIndex) return *v == ourModes();
    if (v->type != REG_SZ || v->data.size() % sizeof(wchar_t) != 0) return false;
    std::wstring s(v->data.size() / sizeof(wchar_t), L'\0');
    if (!s.empty()) std::memcpy(s.data(), v->data.data(), v->data.size());
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    for (const GUID& ours : {common::CLSID_OpenMicLfx, common::CLSID_OpenMicSfx})
        if (CompareStringOrdinal(s.c_str(), -1, braced(ours).c_str(), -1, TRUE) == CSTR_EQUAL) return true;
    return false;
}

std::optional<RegValue> fromBackup(const common::BackupValue& b) {
    if (!b.present) return std::nullopt;
    return RegValue{b.type, b.data};
}

common::BackupValue toBackup(const wchar_t* name, const std::optional<RegValue>& v) {
    common::BackupValue b;
    b.name = name;
    if (v) {
        b.present = true;
        b.type = v->type;
        b.data = v->data;
    }
    return b;
}

const common::BackupValue* findEntry(const common::Backup& b, const wchar_t* name) {
    for (const common::BackupValue& v : b.values)
        if (CompareStringOrdinal(v.name.c_str(), -1, name, -1, TRUE) == CSTR_EQUAL) return &v;
    return nullptr;
}

// For runs that only read: never asked to stop or start anything.
struct NoServices final : IServiceControl {
    bool stopAudio(std::vector<std::wstring>&) override { return false; }
    bool startAudio(const std::vector<std::wstring>&, std::vector<std::wstring>&) override { return false; }
};

// One FxProperties value a mic run changes: what it wrote (nullopt: deleted) and what was there.
struct FxChange {
    const wchar_t* name;
    std::optional<RegValue> wrote, before;
};

// Windows Audio across one run: what went down, whether it is down now, and what did not come back.
struct AudioState {
    std::vector<std::wstring> stopped;
    bool down = false;
    std::vector<std::wstring> notStarted;
};

class MicRun final : public TreeRun {
public:
    // uninstalling: a data folder that fails the checks means no trusted backup rather than a
    // refusal (Ruling 111); the uninstall deletes that folder without reading it.
    MicRun(IRegistry& hklm, IServiceControl& services, const InstallPaths& p, const Mic& mic, bool uninstalling = false)
        : TreeRun(p), hklm_(hklm), services_(services), mic_(mic), uninstalling_(uninstalling) {}

    MicResult add() {
        try {
            if (prepare() && checkAddable() && writeBackup() && writeSettings() && writeFx(addPlan(), !fxKeyExists_)) return succeed();
        } catch (const std::exception&) {
            fail(step_, ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
        }
        return undo();
    }

    MicResult remove() {
        try {
            if (prepare() && writeFx(removePlan(), false, dropsKey(removePlan()))) {
                // FxProperties is final; the files only described it.
                journal_.clear();
                return deleteFiles() ? succeed() : finishDirty();
            }
        } catch (const std::exception&) {
            fail(step_, ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
        }
        return undo();
    }

    // For uninstall(), which writes every mic itself with Windows Audio stopped once. Reads only;
    // false on a failure (result() says why).
    bool prepareRemoval() {
        try {
            return prepare();
        } catch (const std::exception&) {
            return fail(step_, ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
        }
    }
    // What removeMic would write. Empty unless a slot holds OpenMic's or a trusted backup names
    // the mic: a mode list that only looks like OpenMic's on a mic OpenMic never had is not ours.
    std::vector<FxChange> removalPlan() const {
        if (!trusted_ && !holdsOurs(0, current_[0]) && !holdsOurs(1, current_[1])) return {};
        return removePlan();
    }
    // Whether removing 'plan' also deletes the FxProperties key OpenMic created.
    bool dropsKeyAfter(const std::vector<FxChange>& plan) { return dropsKey(plan); }
    bool hasTrustedBackup() const { return trusted_.has_value(); }
    bool dataUnsafe() const { return dataUnsafe_; }
    const std::wstring& fxKey() const { return fxKey_; }
    const MicResult& result() const { return r_; }

    // False on any failure: an unreadable or unsafe state is not reported as wiped.
    bool needsReapply() {
        try {
            if (!prepare() || !trusted_) return false;
            if (!fxKeyExists_) return true;  // Windows dropped the whole key, OpenMic's values with it
            for (size_t i = 0; i < kRecipeCount; ++i) {
                if (i != kModesIndex) {
                    if (!holdsOurs(i, current_[i])) return true;
                    continue;
                }
                // The mode list counts only when OpenMic wrote it (Ruling 101): the backup says it
                // was absent.
                const common::BackupValue* was = findEntry(*trusted_, kRecipe[i]);
                if (was && !was->present && !holdsOurs(i, current_[i])) return true;
            }
        } catch (const std::exception&) {
        }
        return false;
    }

private:
    bool fail(InstallStep, DWORD error, std::wstring detail) override {
        r_.ok = false;
        r_.error = error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
        r_.detail = std::move(detail);
        return false;
    }

    bool refuse(InstallStep step, DWORD error, std::wstring detail) override {
        r_.refusedFolder = true;
        return fail(step, error, std::move(detail));
    }

    MicResult succeed() {
        journal_.clear();
        r_.ok = true;
        r_.error = ERROR_SUCCESS;
        r_.rolledBack = false;
        noteAudio();
        return r_;
    }

    MicResult finishDirty() {
        r_.rolledBack = false;
        noteAudio();
        return r_;
    }

    MicResult undo() {
        r_.rolledBack = journal_.rollback(r_.detail);
        noteAudio();
        return r_;
    }

    // Appends what Windows Audio left behind to the detail.
    void noteAudio() {
        r_.audioStopped = audio_.down;
        if (audio_.down)
            r_.detail += (r_.detail.empty() ? L"" : L"; ") + std::wstring(L"Windows Audio did not start again: ") +
                         joinedNames(audio_.notStarted);
        else if (!audio_.notStarted.empty())
            r_.detail +=
                (r_.detail.empty() ? L"" : L"; ") + std::wstring(L"these services did not start again: ") + joinedNames(audio_.notStarted);
    }

    // Everything both calls need, read before anything changes: the endpoint's key, the checked
    // and held data folder, the current recipe values and the trusted backup (if any).
    bool prepare() {
        step_ = InstallStep::Check;
        backupPath_ = sys::backupFileUnder(p_.dataDir, mic_.guid);
        omicPath_ = sys::micFileUnder(p_.dataDir, mic_.guid);
        if (backupPath_.empty() || omicPath_.empty())
            return fail(step_, ERROR_INVALID_DATA, L"not a usable endpoint GUID or data folder: \"" + mic_.guid + L"\"");
        if (parentOf(parentOf(p_.dataDir)).empty())
            return fail(step_, ERROR_BAD_PATHNAME, L"not a folder two levels below an existing one: " + p_.dataDir);
        fxKey_ = std::wstring(kCaptureEndpointsKey) + L"\\" + mic_.guid + L"\\FxProperties";

        data_ = dataTree(p_);
        if (!openTree(data_)) {
            if (!uninstalling_ || !r_.refusedFolder) return false;
            // Ruling 111: nothing in an unsafe folder is read; the run goes on as if it were missing.
            r_ = MicResult{};
            data_ = Tree{};
            dataUnsafe_ = true;
            dataMissing_ = true;
        }
        step_ = InstallStep::Check;
        for (const Level& level : data_.levels)
            if (!level.held) {
                dataMissing_ = true;
                break;
            }

        hklm_.valueNames(fxKey_);
        DWORD e = GetLastError();
        if (e != ERROR_SUCCESS && e != ERROR_FILE_NOT_FOUND)
            return fail(step_, e, withError(L"cannot read HKLM\\" + fxKey_, e));
        fxKeyExists_ = e == ERROR_SUCCESS;
        for (size_t i = 0; fxKeyExists_ && i < kRecipeCount; ++i) {
            current_[i] = hklm_.get(fxKey_, kRecipe[i]);
            e = GetLastError();
            if (!current_[i] && e != ERROR_FILE_NOT_FOUND)
                return fail(step_, e, withError(L"cannot read HKLM\\" + fxKey_ + L" \"" + kRecipe[i] + L"\"", e));
        }
        return dataMissing_ || loadBackup();
    }

    HANDLE mics() const { return data_.levels.back().held->h; }

    // Opens the mic's .backup and keeps it open (no delete sharing) for the rest of the run, and
    // sets trusted_ when it passes every check (installer.h). An untrusted one is still held, so
    // the run can delete exactly that object.
    bool loadBackup() {
        const std::wstring name = leafOf(backupPath_);
        Handle h;
        DWORD e = openAt(mics(), name, GENERIC_READ | DELETE | READ_CONTROL, FILE_OPEN, 0, nullptr, h);
        if (absent(e)) return true;
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot open " + backupPath_, e));
        FILE_BASIC_INFO basic{};
        FILE_STANDARD_INFO standard{};
        if (!GetFileInformationByHandleEx(h.h, FileBasicInfo, &basic, sizeof(basic)) ||
            !GetFileInformationByHandleEx(h.h, FileStandardInfo, &standard, sizeof(standard))) {
            e = GetLastError();
            return fail(step_, e, withError(L"cannot read " + backupPath_, e));
        }
        backupHeld_ = std::move(h);
        const bool plain = !(basic.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY));
        // A second name could be a link to a file someone else may change.
        if (!plain || standard.NumberOfLinks != 1 || standard.EndOfFile.QuadPart > static_cast<LONGLONG>(common::kMaxBackupBytes))
            return true;
        if (checkOwner(backupHeld_.h, [&](PSID o) { return ownerTrusted(backupPath_, o, false); }) != ERROR_SUCCESS ||
            checkOnlyTrustedWrite(backupHeld_.h, {}, false) != ERROR_SUCCESS)
            return true;
        std::vector<uint8_t> bytes;
        e = readHandle(backupHeld_.h, bytes);
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot read " + backupPath_, e));
        common::Backup b;
        if (!common::backupFromText(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), b) ||
            CompareStringOrdinal(b.endpointGuid.c_str(), -1, mic_.guid.c_str(), -1, TRUE) != CSTR_EQUAL)
            return true;
        trusted_ = std::move(b);
        trustedBytes_ = std::move(bytes);
        return true;
    }

    bool checkAddable() {
        if (dataMissing_)
            return fail(step_, ERROR_PATH_NOT_FOUND, L"OpenMic's data folder " + p_.dataDir + L" is missing; install OpenMic again");
        // The caller's list may be old: classify the endpoint as it is now.
        const std::vector<Mic> now = classifyMics(hklm_, {Endpoint{mic_.endpointId, mic_.guid, mic_.name}});
        if (now.size() != 1 || now[0].state == MicState::NotSupported)
            return fail(step_, ERROR_NOT_SUPPORTED,
                        L"OpenMic cannot go on this mic yet: its filter settings hold something OpenMic does not understand");
        return true;
    }

    // Ruling 102: the current value, or the existing trusted entry where the value is already ours.
    common::Backup newBackup() const {
        common::Backup b;
        b.endpointGuid = mic_.guid;
        // A key OpenMic made earlier stays OpenMic's through a re-add.
        b.fxKeyAbsent = !fxKeyExists_ || (trusted_ && trusted_->fxKeyAbsent);
        for (size_t i = 0; i < kRecipeCount; ++i) {
            const common::BackupValue* was = trusted_ ? findEntry(*trusted_, kRecipe[i]) : nullptr;
            if (holdsOurs(i, current_[i]))
                b.values.push_back(was ? *was : toBackup(kRecipe[i], std::nullopt));
            else
                b.values.push_back(toBackup(kRecipe[i], current_[i]));
            b.values.back().name = kRecipe[i];
        }
        return b;
    }

    bool writeBackup() {
        step_ = InstallStep::DataFolder;
        std::string text;
        if (!common::backupToText(newBackup(), text))
            return fail(step_, ERROR_INVALID_DATA, L"a value on this mic is too large to back up");
        const std::wstring name = leafOf(backupPath_);
        if (backupHeld_.valid()) {
            const DWORD e = deleteHeld(backupHeld_);
            if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot replace " + backupPath_, e));
        }
        // Only a trusted backup comes back on undo; an untrusted one is not restored under the
        // admin-only descriptor, which would make its bytes trusted.
        const std::shared_ptr<Handle> dir = data_.levels.back().held;
        const wchar_t* sddl = descriptor(kBackupFileSddl);
        journal_.add(trusted_ ? L"restore " + backupPath_ : L"delete " + backupPath_,
                     [dir, name, sddl, old = trusted_ ? std::optional<std::vector<uint8_t>>(trustedBytes_) : std::nullopt] {
                         const DWORD e = deleteAt(dir->h, name);
                         if (e != ERROR_SUCCESS || !old) return e;
                         const sys::SecurityDescriptor sd(sddl);
                         return sd.valid() ? writeAt(dir->h, name, *old, sd.get()) : GetLastError();
                     });
        const sys::SecurityDescriptor sd(sddl);
        if (!sd.valid()) {
            const DWORD e = GetLastError();
            return fail(step_, e, withError(L"cannot build the descriptor for " + backupPath_, e));
        }
        const DWORD e = writeAt(dir->h, name,
                                std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()), sd.get());
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot write " + backupPath_, e));
        return true;
    }

    // Flat (the mic as it sounds, the starting point), unless the mic already has a settings file (an earlier add, or the
    // user's own): those settings are the user's and stay.
    bool writeSettings() {
        const std::wstring name = leafOf(omicPath_);
        common::MicMeta meta{};
        for (size_t i = 0; i < mic_.endpointId.size() && i + 1 < std::size(meta.endpointId); ++i)
            meta.endpointId[i] = mic_.endpointId[i];
        strcpy_s(meta.voice, dsp::voiceName(dsp::Voice::Flat));
        const std::string text = common::toText(dsp::preset(dsp::Voice::Flat), meta);
        const DWORD e =
            createInheritingAt(mics(), name, std::span<const uint8_t>(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
        if (e == ERROR_ALREADY_EXISTS) return true;
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot write " + omicPath_, e));
        const std::shared_ptr<Handle> dir = data_.levels.back().held;
        journal_.add(L"delete " + omicPath_, [dir, name] { return deleteAt(dir->h, name); });
        return true;
    }

    std::vector<FxChange> addPlan() const {
        std::vector<FxChange> plan;
        for (size_t i = 0; i < kRecipeCount; ++i) {
            // Ruling 101: an existing mode list is kept.
            if (i == kModesIndex && current_[i]) continue;
            const RegValue want = ourValue(i);
            if (current_[i] != want) plan.push_back({kRecipe[i], want, current_[i]});
        }
        return plan;
    }

    std::vector<FxChange> removePlan() const {
        std::vector<FxChange> plan;
        for (size_t i = 0; fxKeyExists_ && i < kRecipeCount; ++i) {
            if (!holdsOurs(i, current_[i])) continue;  // a driver's newer value, or never ours
            const common::BackupValue* was = trusted_ ? findEntry(*trusted_, kRecipe[i]) : nullptr;
            const std::optional<RegValue> target = was ? fromBackup(*was) : std::nullopt;
            if (target != current_[i]) plan.push_back({kRecipe[i], target, current_[i]});
        }
        return plan;
    }

    bool putValue(const wchar_t* name, const std::optional<RegValue>& v) {
        if (v ? hklm_.set(fxKey_, name, *v) : hklm_.del(fxKey_, name)) return true;
        return !v && GetLastError() == ERROR_FILE_NOT_FOUND;
    }

    bool startAudio() {
        if (!audio_.down) return true;
        const bool ok = services_.startAudio(audio_.stopped, audio_.notStarted);
        if (!ok && audio_.notStarted.empty()) audio_.notStarted.push_back(withError(L"Windows Audio", GetLastError()));
        audio_.down = !ok;
        return ok;
    }

    bool stopAudio() {
        audio_.down = true;  // set first: a stop that fails half way still starts what went down
        return services_.stopAudio(audio_.stopped);
    }

    // Whether the FxProperties key exists. An unreadable key counts as there: the delete that
    // follows then reports the real error.
    bool fxKeyThere() {
        hklm_.valueNames(fxKey_);
        return GetLastError() != ERROR_FILE_NOT_FOUND;
    }

    // remove: the key goes too when OpenMic created it and the plan leaves it with nothing in it.
    // Any doubt keeps it: a key Windows has put something in is Windows' now.
    bool dropsKey(const std::vector<FxChange>& plan) {
        if (!trusted_ || !trusted_->fxKeyAbsent || !fxKeyExists_) return false;
        const std::vector<std::wstring> subkeys = hklm_.subkeys(fxKey_);
        if (GetLastError() != ERROR_SUCCESS || !subkeys.empty()) return false;
        const std::vector<std::wstring> names = hklm_.valueNames(fxKey_);
        if (GetLastError() != ERROR_SUCCESS) return false;
        for (const std::wstring& name : names) {
            const auto deleted = std::find_if(plan.begin(), plan.end(), [&](const FxChange& c) {
                return !c.wrote && CompareStringOrdinal(c.name, -1, name.c_str(), -1, TRUE) == CSTR_EQUAL;
            });
            if (deleted == plan.end()) return false;
        }
        return true;
    }

    // Deletes the key once empty; one that is gone or holds something is fine to leave.
    DWORD dropEmptyKey() {
        if (hklm_.deleteEmptyKeyAsRestore(fxKey_)) return ERROR_SUCCESS;
        const DWORD e = GetLastError();
        return e == ERROR_DIR_NOT_EMPTY || e == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : e;
    }

    // Puts back each change whose value still holds what this run wrote, with Windows Audio
    // stopped: directly when it is already down, otherwise stopped and started around the writes.
    // A key this run created goes again once empty; one this run deleted comes back first.
    DWORD restoreFx(const std::vector<FxChange>& changes) {
        std::vector<const FxChange*> todo;
        bool putsAny = false;
        for (const FxChange& c : changes) {
            const std::optional<RegValue> now = hklm_.get(fxKey_, c.name);
            const DWORD e = GetLastError();
            if (!now && e != ERROR_FILE_NOT_FOUND) return e;
            if (now == c.wrote) {
                todo.push_back(&c);
                putsAny = putsAny || c.before.has_value();
            }
        }
        const bool there = fxKeyThere();
        const bool drop = createdKey_ && there;
        const bool remake = droppedKey_ && !there && putsAny;
        if (todo.empty() && !drop) return ERROR_SUCCESS;
        const bool stopHere = !audio_.down;
        if (stopHere && !stopAudio()) {
            const DWORD e = GetLastError();
            startAudio();
            return e;
        }
        DWORD first = ERROR_SUCCESS;
        if (remake && !hklm_.createKeyAsRestore(fxKey_) && GetLastError() != ERROR_ALREADY_EXISTS) first = GetLastError();
        for (const FxChange* c : todo)
            if (!putValue(c->name, c->before) && first == ERROR_SUCCESS) first = GetLastError();
        if (drop) {
            const DWORD e = dropEmptyKey();
            if (first == ERROR_SUCCESS) first = e;
        }
        if (stopHere && !startAudio() && first == ERROR_SUCCESS) first = ERROR_SERVICE_NOT_ACTIVE;
        return first;
    }

    // Ruling 98: stop, write, start, then read back with audio running. createKey: FxProperties
    // is missing (Windows 10 often has none) and is created first. dropKey: the key OpenMic
    // created goes once the plan has emptied it.
    bool writeFx(const std::vector<FxChange>& plan, bool createKey = false, bool dropKey = false) {
        step_ = InstallStep::Audio;
        if (plan.empty() && !dropKey) return true;
        journal_.add(L"start Windows Audio", [this] {
            startAudio();
            return static_cast<DWORD>(ERROR_SUCCESS);  // reported through audioStopped
        });
        if (!stopAudio()) {
            const DWORD e = GetLastError();
            return fail(step_, e, withError(L"Windows Audio did not stop, so this mic's filter settings were not changed", e));
        }
        step_ = InstallStep::Registry;
        if (createKey) {
            if (!hklm_.createKeyAsRestore(fxKey_)) {
                const DWORD e = GetLastError();
                return fail(step_, e, withError(L"cannot create HKLM\\" + fxKey_, e));
            }
            createdKey_ = true;
        }
        journal_.add(L"restore the filter settings in HKLM\\" + fxKey_, [this, plan] { return restoreFx(plan); });
        for (const FxChange& c : plan)
            if (!putValue(c.name, c.wrote)) {
                const DWORD e = GetLastError();
                return fail(step_, e, withError(L"cannot write HKLM\\" + fxKey_ + L" \"" + c.name + L"\"", e));
            }
        if (dropKey) {
            const DWORD e = dropEmptyKey();
            if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"cannot delete HKLM\\" + fxKey_, e));
            droppedKey_ = !fxKeyThere();
        }
        step_ = InstallStep::Audio;
        if (!startAudio()) {
            const DWORD e = GetLastError();
            return fail(step_, e == ERROR_SUCCESS ? ERROR_SERVICE_NOT_ACTIVE : e, L"Windows Audio did not start again");
        }
        r_.restartedAudio = true;
        for (const FxChange& c : plan) {
            const std::optional<RegValue> now = hklm_.get(fxKey_, c.name);
            const DWORD e = GetLastError();
            if (!now && e != ERROR_FILE_NOT_FOUND) return fail(step_, e, withError(L"cannot read back HKLM\\" + fxKey_, e));
            if (now != c.wrote)
                return fail(step_, ERROR_INVALID_DATA,
                            L"Windows did not keep the filter settings for this mic after restarting audio (HKLM\\" + fxKey_ +
                                L" \"" + c.name + L"\")");
        }
        return true;
    }

    bool deleteFiles() {
        if (dataMissing_) return true;
        step_ = InstallStep::DataFolder;
        DWORD e = deleteAt(mics(), leafOf(omicPath_));
        if (e != ERROR_SUCCESS) return fail(step_, e, withError(L"this mic is off, but " + omicPath_ + L" could not be deleted", e));
        if (backupHeld_.valid()) {
            e = deleteHeld(backupHeld_);
            if (e != ERROR_SUCCESS)
                return fail(step_, e, withError(L"this mic is off, but " + backupPath_ + L" could not be deleted", e));
        }
        return true;
    }

    IRegistry& hklm_;
    IServiceControl& services_;
    const Mic& mic_;
    MicResult r_;
    AudioState audio_;
    Tree data_;
    const bool uninstalling_;
    bool dataMissing_ = false;  // a data folder level does not exist (or, uninstalling, is unsafe)
    bool dataUnsafe_ = false;   // uninstalling: a data folder level failed the checks
    std::wstring backupPath_, omicPath_, fxKey_;
    bool fxKeyExists_ = false;
    bool createdKey_ = false;  // this run created FxProperties
    bool droppedKey_ = false;  // this run deleted FxProperties
    std::optional<RegValue> current_[kRecipeCount];
    Handle backupHeld_;  // the .backup found by prepare(), trusted or not
    std::optional<common::Backup> trusted_;
    std::vector<uint8_t> trustedBytes_;
};

}  // namespace

MicResult addMic(IRegistry& hklm, IServiceControl& services, const InstallPaths& paths, const Mic& mic) {
    return MicRun(hklm, services, paths, mic).add();
}

MicResult removeMic(IRegistry& hklm, IServiceControl& services, const InstallPaths& paths, const Mic& mic) {
    return MicRun(hklm, services, paths, mic).remove();
}

ExitCode exitCodeFor(const MicResult& r) {
    if (r.ok) return ExitCode::Ok;
    if (r.refusedFolder) return ExitCode::UnsafeFolder;
    // A change left in place outranks audio: the detail names both.
    if (!r.rolledBack) return ExitCode::MicFailedDirty;
    return r.audioStopped ? ExitCode::MicFailedAudioDown : ExitCode::MicFailed;
}

std::vector<Mic> micsNeedingReapply(IRegistry& hklm, const InstallPaths& paths, const std::vector<Mic>& mics) {
    std::vector<Mic> out;
    NoServices none;
    for (const Mic& mic : mics)
        if (MicRun(hklm, none, paths, mic).needsReapply()) out.push_back(mic);
    return out;
}


// ---------------------------------------------------------------------------------------------
// uninstall, readInstallSnapshot, stageUninstallHelper

namespace {

// Sets or deletes (nullopt) one FxProperties value; deleting a missing value is fine.
bool putFx(IRegistry& hklm, const std::wstring& key, const wchar_t* name, const std::optional<RegValue>& v) {
    if (v ? hklm.set(key, name, *v) : hklm.del(key, name)) return true;
    return !v && GetLastError() == ERROR_FILE_NOT_FOUND;
}

// A Run value's data names exe (case-insensitively, quoted or not).
bool namesExe(const RegValue& v, const std::wstring& exe) {
    if ((v.type != REG_SZ && v.type != REG_EXPAND_SZ) || v.data.size() % sizeof(wchar_t) != 0) return false;
    std::wstring s(v.data.size() / sizeof(wchar_t), L'\0');
    if (!s.empty()) std::memcpy(s.data(), v.data.data(), v.data.size());
    if (s.size() < exe.size()) return false;
    for (size_t at = 0; at + exe.size() <= s.size(); ++at)
        if (CompareStringOrdinal(s.c_str() + at, static_cast<int>(exe.size()), exe.c_str(), static_cast<int>(exe.size()),
                                 TRUE) == CSTR_EQUAL)
            return true;
    return false;
}

// A Capture subkey that is an endpoint's: a braced GUID.
bool isGuidName(const std::wstring& name) {
    GUID g{};
    return name.size() == 38 && SUCCEEDED(IIDFromString(name.c_str(), &g));
}

class Uninstaller {
public:
    Uninstaller(IRegistry& hklm, IRegistry& hkcu, IServiceControl& services, const InstallPaths& p)
        : hklm_(hklm), hkcu_(hkcu), services_(services), p_(p) {}

    UninstallReport run() {
        try {
            body();
        } catch (const std::exception&) {
            note(ERROR_NOT_ENOUGH_MEMORY, L"out of memory or an unexpected error");
        }
        r_.ok = r_.error == ERROR_SUCCESS;
        return r_;
    }

private:
    struct Planned {
        std::wstring guid, key;
        std::vector<FxChange> plan;
        bool dropKey = false;  // the FxProperties key OpenMic created goes too
    };

    void note(DWORD e, const std::wstring& what) {
        if (e == ERROR_SUCCESS) e = ERROR_GEN_FAILURE;
        if (r_.error == ERROR_SUCCESS) r_.error = e;
        r_.detail += (r_.detail.empty() ? L"" : L"; ") + withError(what, e);
    }

    // Reads every endpoint and decides what each needs; nothing changes here.
    bool plan() {
        const std::vector<std::wstring> endpoints = hklm_.subkeys(kCaptureEndpointsKey);
        const DWORD e = GetLastError();
        if (e != ERROR_SUCCESS && e != ERROR_FILE_NOT_FOUND) {
            note(e, std::wstring(L"cannot read HKLM\\") + kCaptureEndpointsKey + L"; nothing was removed");
            return false;
        }
        NoServices none;
        for (const std::wstring& guid : endpoints) {
            if (!isGuidName(guid)) continue;
            const Mic mic{L"", guid, guid, MicState::Free, std::nullopt, std::nullopt};
            // Destroyed at the end of each pass: it holds the data folder and the .backup open
            // without delete sharing, which must not outlive the plan.
            MicRun run(hklm_, none, p_, mic, true);
            if (!run.prepareRemoval()) {
                note(run.result().error, run.result().detail + L"; nothing was removed");
                return false;
            }
            r_.unsafeDataFolder = r_.unsafeDataFolder || run.dataUnsafe();
            std::vector<FxChange> changes = run.removalPlan();
            const bool dropKey = run.dropsKeyAfter(changes);
            if (changes.empty() && !dropKey) continue;
            r_.mics.push_back(guid);
            if (!run.hasTrustedBackup()) r_.micsWithoutBackup.push_back(guid);
            planned_.push_back({guid, run.fxKey(), std::move(changes), dropKey});
        }
        return true;
    }

    bool startAudio() {
        const bool ok = services_.startAudio(audio_.stopped, audio_.notStarted);
        if (!ok && audio_.notStarted.empty()) audio_.notStarted.push_back(withError(L"Windows Audio", GetLastError()));
        audio_.down = !ok;
        return ok;
    }

    // Puts back, newest first, the values this run wrote that still hold what it wrote.
    void undoMics(size_t written) {
        size_t n = 0;
        std::vector<std::pair<const Planned*, const FxChange*>> done;
        for (const Planned& m : planned_)
            for (const FxChange& c : m.plan)
                if (n++ < written) done.emplace_back(&m, &c);
        for (auto it = done.rbegin(); it != done.rend(); ++it) {
            const auto& [m, c] = *it;
            if (hklm_.get(m->key, c->name) != c->wrote) continue;
            if (!putFx(hklm_, m->key, c->name, c->before)) {
                r_.removedAnything = true;  // a change was left in place
                note(GetLastError(), L"could not put back HKLM\\" + m->key + L" \"" + c->name + L"\"");
            }
        }
    }

    void removeShortcutFiles() {
        const DWORD e = removeShortcuts(p_);
        if (e != ERROR_SUCCESS) note(e, L"cannot remove the Start menu or desktop shortcut");
    }

    void removeRunValues() {
        for (IRegistry* reg : {&hklm_, &hkcu_}) {
            const DWORD e = removeRunValue(*reg, p_);
            if (e != ERROR_SUCCESS)
                note(e, std::wstring(L"cannot remove the ") + (reg == &hklm_ ? L"HKLM" : L"HKCU") + L" start-with-Windows entry");
        }
    }

    void body() {
        if (parentOf(parentOf(p_.programDir)).empty() || parentOf(parentOf(p_.dataDir)).empty())
            return note(ERROR_PATH_NOT_FOUND, L"the program or data folder could not be found; nothing was removed");
        if (!plan()) return;

        // Ruling 110: one stop around everything, mics first.
        audio_.down = true;  // set first: a stop that fails half way still starts what went down
        if (!services_.stopAudio(audio_.stopped)) {
            const DWORD e = GetLastError();
            startAudio();
            r_.audioStopped = audio_.down;
            return note(e, L"Windows Audio did not stop, so nothing was removed");
        }
        size_t written = 0;
        for (const Planned& m : planned_)
            for (const FxChange& c : m.plan) {
                if (!putFx(hklm_, m.key, c.name, c.wrote)) {
                    const DWORD e = GetLastError();
                    note(e, L"cannot write HKLM\\" + m.key + L" \"" + c.name + L"\", so nothing was removed");
                    undoMics(written);
                    finishAudio();
                    return;
                }
                ++written;
            }

        r_.removedAnything = true;
        // Keys OpenMic created, now empty. One Windows has put something in since stays; a failure
        // is reported, and the values are not put back for it.
        for (const Planned& m : planned_) {
            if (!m.dropKey || hklm_.deleteEmptyKeyAsRestore(m.key)) continue;
            const DWORD e = GetLastError();
            if (e != ERROR_DIR_NOT_EMPTY && e != ERROR_FILE_NOT_FOUND) note(e, L"cannot delete HKLM\\" + m.key);
        }
        const auto noted = [this](DWORD e, const std::wstring& what) { note(e, what); };
        removeMachineParts(hklm_, p_, true, noted);
        removeRunValues();
        removeShortcutFiles();
        if (finishAudio()) r_.restartedAudio = true;

        for (const Planned& m : planned_)
            for (const FxChange& c : m.plan) {
                const std::optional<RegValue> now = hklm_.get(m.key, c.name);
                const DWORD e = GetLastError();
                if (!now && e != ERROR_FILE_NOT_FOUND)
                    note(e, L"cannot read back HKLM\\" + m.key);
                else if (now != c.wrote)
                    note(ERROR_INVALID_DATA, L"Windows changed HKLM\\" + m.key + L" \"" + c.name + L"\" again after audio restarted");
            }
    }

    // Starts what went down and notes what did not come back; true when audio is back.
    bool finishAudio() {
        if (startAudio()) {
            if (!audio_.notStarted.empty())
                r_.detail += (r_.detail.empty() ? L"" : L"; ") + std::wstring(L"these services did not start again: ") +
                             joinedNames(audio_.notStarted);
            return true;
        }
        r_.audioStopped = true;
        note(ERROR_SERVICE_NOT_ACTIVE, L"Windows Audio did not start again: " + joinedNames(audio_.notStarted));
        return false;
    }

    IRegistry& hklm_;
    IRegistry& hkcu_;
    IServiceControl& services_;
    const InstallPaths& p_;
    UninstallReport r_;
    AudioState audio_;
    std::vector<Planned> planned_;
};

// Opens the checked Program Files levels and reads install.snap through them (Ruling 107).
class SnapshotReader final : public TreeRun {
public:
    explicit SnapshotReader(const InstallPaths& p) : TreeRun(p) {}

    DWORD read(Snapshot& out, std::wstring& detail) {
        try {
            const DWORD e = readTrusted(out);
            detail = detail_;
            return e;
        } catch (const std::exception&) {
            detail = L"out of memory or an unexpected error";
            return ERROR_NOT_ENOUGH_MEMORY;
        }
    }

private:
    bool fail(InstallStep, DWORD error, std::wstring detail) override {
        error_ = error == ERROR_SUCCESS ? ERROR_GEN_FAILURE : error;
        detail_ = std::move(detail);
        return false;
    }
    bool refuse(InstallStep step, DWORD error, std::wstring detail) override { return fail(step, error, std::move(detail)); }
    DWORD failed(DWORD error, std::wstring detail) {
        fail(step_, error, std::move(detail));
        return error_;
    }

    DWORD readTrusted(Snapshot& out) {
        if (parentOf(parentOf(p_.programDir)).empty()) return failed(ERROR_BAD_PATHNAME, L"no program folder to read");
        Tree t = programTree(p_);
        if (!openTree(t)) return error_;
        const std::wstring snap = p_.programDir + L"\\" + kInstallSnapshotName;
        const std::shared_ptr<Handle> dir = t.levels.back().held;
        if (!dir) return failed(ERROR_FILE_NOT_FOUND, p_.programDir + L" does not exist");
        Handle f;
        DWORD e = openAt(dir->h, kInstallSnapshotName, GENERIC_READ | READ_CONTROL, FILE_OPEN, 0, nullptr, f);
        if (e != ERROR_SUCCESS) return failed(absent(e) ? ERROR_FILE_NOT_FOUND : e, withError(L"cannot open " + snap, e));
        FILE_BASIC_INFO basic{};
        FILE_STANDARD_INFO standard{};
        if (!GetFileInformationByHandleEx(f.h, FileBasicInfo, &basic, sizeof(basic)) ||
            !GetFileInformationByHandleEx(f.h, FileStandardInfo, &standard, sizeof(standard))) {
            e = GetLastError();
            return failed(e, withError(L"cannot read " + snap, e));
        }
        if ((basic.FileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) || standard.NumberOfLinks != 1)
            return failed(ERROR_INVALID_DATA, snap + L" is not a plain file with one name");
        if (checkOwner(f.h, [&](PSID o) { return ownerTrusted(snap, o, false); }) != ERROR_SUCCESS)
            return failed(ERROR_INVALID_OWNER, snap + L" is not owned by Administrators or SYSTEM");
        if (checkOnlyTrustedWrite(f.h, {}, false) != ERROR_SUCCESS)
            return failed(ERROR_INVALID_ACL, snap + L" can be changed by accounts other than administrators");
        std::vector<uint8_t> bytes;
        e = readHandle(f.h, bytes);
        if (e != ERROR_SUCCESS) return failed(e, withError(L"cannot read " + snap, e));
        std::optional<Snapshot> decoded = decode(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        if (!decoded) return failed(ERROR_INVALID_DATA, snap + L" is not a snapshot OpenMic can read");
        out = std::move(*decoded);
        return ERROR_SUCCESS;
    }

    DWORD error_ = ERROR_SUCCESS;
    std::wstring detail_;
};

}  // namespace

DWORD removeRunValue(IRegistry& reg, const InstallPaths& paths) {
    try {
        const std::optional<RegValue> v = reg.get(kRunKey, kRunValueName);
        const DWORD e = GetLastError();
        if (!v) return e == ERROR_FILE_NOT_FOUND ? ERROR_SUCCESS : e;
        if (paths.programDir.empty() || !namesExe(*v, paths.programDir + L"\\" + kExeName)) return ERROR_SUCCESS;
        return reg.del(kRunKey, kRunValueName) ? ERROR_SUCCESS : GetLastError();
    } catch (const std::exception&) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
}

DWORD setStartWithWindows(IRegistry& hkcu, const InstallPaths& paths, bool on) {
    if (paths.programDir.empty()) return ERROR_PATH_NOT_FOUND;
    if (!on) return removeRunValue(hkcu, paths);
    try {
        if (!hkcu.createKey(kRunKey)) return GetLastError();
        const std::wstring data = L"\"" + paths.programDir + L"\\" + kExeName + L"\" --startup";
        return hkcu.set(kRunKey, kRunValueName, sz(data)) ? ERROR_SUCCESS : GetLastError();
    } catch (const std::exception&) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
}

bool startsWithWindows(IRegistry& hkcu, const InstallPaths& paths) {
    if (paths.programDir.empty()) return false;
    try {
        const std::optional<RegValue> v = hkcu.get(kRunKey, kRunValueName);
        return v && namesExe(*v, paths.programDir + L"\\" + kExeName);
    } catch (const std::exception&) {
        return false;
    }
}

UninstallReport uninstall(IRegistry& hklm, IRegistry& hkcu, IServiceControl& services, const InstallPaths& paths) {
    return Uninstaller(hklm, hkcu, services, paths).run();
}

DWORD readInstallSnapshot(const InstallPaths& paths, Snapshot& out, std::wstring& detail) {
    return SnapshotReader(paths).read(out, detail);
}

DWORD stageUninstallHelper(const InstallPaths& paths, unsigned long id, std::span<const uint8_t> exe, std::wstring& exeOut) {
    exeOut.clear();
    try {
        const std::wstring top = parentOf(parentOf(paths.programDir));
        if (top.empty()) return ERROR_BAD_PATHNAME;
        Handle topHeld;
        DWORD e = openTop(top, topHeld);
        if (e != ERROR_SUCCESS) return e;
        const std::wstring name = kUninstallHelperPrefix + std::to_wstring(id);
        const auto sddl = [&](const wchar_t* s) { return paths.assignAdministratorsOwner ? s : sys::withoutAdminOwner(s); };
        const sys::SecurityDescriptor dirSd(sddl(kHelperDirSddl));
        const sys::SecurityDescriptor fileSd(sddl(kHelperFileSddl));
        if (!dirSd.valid() || !fileSd.valid()) return GetLastError();
        // FILE_CREATE: a folder of that name already there, planted or left over, is never used.
        Handle dir;
        e = openAt(topHeld.h, name, kDirRead | DELETE, FILE_CREATE, FILE_DIRECTORY_FILE, dirSd.get(), dir);
        if (e != ERROR_SUCCESS) return e;
        e = writeAt(dir.h, kExeName, exe, fileSd.get());
        if (e != ERROR_SUCCESS) {
            deleteAt(dir.h, kExeName);
            deleteHeld(dir);
            return e;
        }
        exeOut = top + L"\\" + name + L"\\" + kExeName;
        return ERROR_SUCCESS;
    } catch (const std::exception&) {
        return ERROR_NOT_ENOUGH_MEMORY;
    }
}

ExitCode exitCodeFor(const UninstallReport& r) {
    if (r.ok) return ExitCode::Ok;
    return r.removedAnything ? ExitCode::UninstallIncomplete : ExitCode::UninstallFailed;
}

}  // namespace om::install
