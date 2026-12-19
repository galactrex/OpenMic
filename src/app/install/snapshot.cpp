#include "app/install/snapshot.h"

#include "app/install/installer.h"

#include <set>

#include "app/install/endpoints.h"
#include "common/ids.h"

#include <windows.h>

#include <bcrypt.h>
#include <combaseapi.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <algorithm>
#include <climits>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <exception>
#include <memory>
#include <new>
#include <utility>

// No KEY_WOW64_64KEY anywhere: OpenMic is x64 only, so the native registry view and the native
// Program Files are the ones the installer writes. A 32-bit build would silently snapshot the
// redirected views instead.
static_assert(sizeof(void*) == 8, "the snapshot reads the native views; x64 builds only");

namespace om::install {

namespace {

// ---------------------------------------------------------------------------------------------
// Shared text helpers

std::wstring unreadable(DWORD code) { return L"<unreadable: " + std::to_wstring(code) + L">"; }

// "<unreadable: " + 1 to 10 decimal digits (a DWORD) + ">".
bool isUnreadable(std::wstring_view s) {
    constexpr std::wstring_view kOpen = L"<unreadable: ";
    if (!s.starts_with(kOpen) || !s.ends_with(L'>')) return false;
    const std::wstring_view digits = s.substr(kOpen.size(), s.size() - kOpen.size() - 1);
    if (digits.empty() || digits.size() > 10) return false;
    for (wchar_t c : digits)
        if (c < L'0' || c > L'9') return false;
    return true;
}

const wchar_t kHexDigits[] = L"0123456789abcdef";

std::wstring toHex(const uint8_t* p, size_t n) {
    std::wstring s;
    s.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
        s += kHexDigits[p[i] >> 4];
        s += kHexDigits[p[i] & 0xF];
    }
    return s;
}

int hexValue(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

// Canonical lowercase hex with an even number of digits; false otherwise.
bool fromHex(std::wstring_view s, std::vector<uint8_t>& out) {
    out.clear();
    if (s.size() % 2 != 0) return false;
    for (size_t i = 0; i < s.size(); i += 2) {
        if (!((s[i] >= L'0' && s[i] <= L'9') || (s[i] >= L'a' && s[i] <= L'f'))) return false;
        if (!((s[i + 1] >= L'0' && s[i + 1] <= L'9') || (s[i + 1] >= L'a' && s[i + 1] <= L'f'))) return false;
        out.push_back(static_cast<uint8_t>(hexValue(s[i]) * 16 + hexValue(s[i + 1])));
    }
    return true;
}

// Canonical decimal: digits only, no leading zero unless it is "0", fits in 64 bits.
bool parseDecimal(std::wstring_view s, uint64_t& out) {
    if (s.empty() || s.size() > 20 || (s.size() > 1 && s[0] == L'0')) return false;
    uint64_t v = 0;
    for (wchar_t c : s) {
        if (c < L'0' || c > L'9') return false;
        const uint64_t d = static_cast<uint64_t>(c - L'0');
        if (v > (UINT64_MAX - d) / 10) return false;
        v = v * 10 + d;
    }
    out = v;
    return true;
}

std::wstring linkState(DWORD tag) {
    wchar_t buf[16] = {};
    swprintf_s(buf, L"link 0x%08X", tag);
    return buf;
}

bool isLinkState(std::wstring_view s) {
    if (s.size() != 15 || !s.starts_with(L"link 0x")) return false;
    for (wchar_t c : s.substr(7))
        if (!((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'F'))) return false;
    return true;
}

bool equalNoCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size() || a.size() > INT_MAX) return false;
    if (a.empty()) return true;
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

const wchar_t* serviceStateName(ServiceState s) {
    switch (s) {
        case ServiceState::NotInstalled: return L"not installed";
        case ServiceState::Stopped: return L"Stopped";
        case ServiceState::StartPending: return L"StartPending";
        case ServiceState::StopPending: return L"StopPending";
        case ServiceState::Running: return L"Running";
        case ServiceState::ContinuePending: return L"ContinuePending";
        case ServiceState::PausePending: return L"PausePending";
        case ServiceState::Paused: return L"Paused";
    }
    return L"?";
}

bool isServiceStateName(std::wstring_view s) {
    for (int i = 0; i <= static_cast<int>(ServiceState::Paused); ++i)
        if (s == serviceStateName(static_cast<ServiceState>(i))) return true;
    return false;
}

// ---------------------------------------------------------------------------------------------
// Registry capture

// Registry keys nest at most 512 deep; a symbolic link pointing back up the tree would otherwise
// make the walk run until the paths grow too long. Nothing OpenMic touches is half this deep.
constexpr int kMaxKeyDepth = 64;

// Records key (with its values and everything below it). A scope key that does not exist is
// recorded as "absent"; a key below it that vanishes during the walk is simply not there.
void captureKeyTree(IRegistry& reg, const std::wstring& hive, const std::wstring& key, bool scopeKey, int depth,
                    Snapshot& s) {
    const Location at{EntryKind::Key, hive + L"\\" + key, L""};
    if (depth > kMaxKeyDepth) {
        s.entries[at] = unreadable(ERROR_CANT_RESOLVE_FILENAME);
        return;
    }
    const std::vector<std::wstring> subkeys = reg.subkeys(key);
    const DWORD listed = GetLastError();
    if (listed == ERROR_FILE_NOT_FOUND) {
        if (scopeKey) s.entries[at] = L"absent";
        return;
    }
    if (listed != ERROR_SUCCESS) {
        s.entries[at] = unreadable(listed);
        return;
    }
    const std::vector<std::wstring> names = reg.valueNames(key);
    const DWORD named = GetLastError();
    if (named == ERROR_FILE_NOT_FOUND && !scopeKey) return;
    s.entries[at] = named == ERROR_SUCCESS ? std::wstring(L"present") : unreadable(named);
    if (named == ERROR_SUCCESS) {
        for (const std::wstring& name : names) {
            const std::optional<RegValue> v = reg.get(key, name);
            const DWORD read = GetLastError();
            const Location vat{EntryKind::Value, at.where, name};
            if (v)
                s.entries[vat] = std::to_wstring(v->type) + L" " + toHex(v->data.data(), v->data.size());
            else if (read != ERROR_FILE_NOT_FOUND)  // deleted between listing and reading
                s.entries[vat] = unreadable(read);
        }
    }
    // Subkeys are walked even when the values could not be listed: more evidence, not less.
    for (const std::wstring& sub : subkeys) captureKeyTree(reg, hive, key + L"\\" + sub, false, depth + 1, s);
}

void captureRegistry(IRegistry& reg, Hive hive, const RegScope& r, Snapshot& s) {
    const std::wstring h = hive == Hive::HKLM ? L"HKLM" : L"HKCU";
    if (r.perSubkey.empty()) {
        captureKeyTree(reg, h, r.key, true, 0, s);
        return;
    }
    const Location at{EntryKind::Key, h + L"\\" + r.key, L""};
    const std::vector<std::wstring> subkeys = reg.subkeys(r.key);
    const DWORD listed = GetLastError();
    if (listed == ERROR_FILE_NOT_FOUND) {
        s.entries[at] = L"absent";
        return;
    }
    if (listed != ERROR_SUCCESS) {
        s.entries[at] = unreadable(listed);
        return;
    }
    // The parent's own values are not in scope (the Capture key holds none); only its presence.
    s.entries[at] = L"present";
    for (const std::wstring& sub : subkeys) captureKeyTree(reg, h, r.key + L"\\" + sub + L"\\" + r.perSubkey, true, 0, s);
}

// ---------------------------------------------------------------------------------------------
// File capture

struct Handle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Handle() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    }
};

struct FindHandle {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~FindHandle() {
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
    }
};

// Size and SHA-256 of the file's bytes, read through one handle so both describe the same bytes.
std::wstring fileState(const std::wstring& path) {
    Handle f;
    f.h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                      OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (f.h == INVALID_HANDLE_VALUE) return unreadable(GetLastError());

    BCRYPT_ALG_HANDLE alg = nullptr;
    NTSTATUS st = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (!BCRYPT_SUCCESS(st)) return unreadable(static_cast<DWORD>(st));
    const std::unique_ptr<void, void (*)(void*)> algGuard(alg, [](void* a) { BCryptCloseAlgorithmProvider(a, 0); });
    BCRYPT_HASH_HANDLE hash = nullptr;
    st = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
    if (!BCRYPT_SUCCESS(st)) return unreadable(static_cast<DWORD>(st));
    const std::unique_ptr<void, void (*)(void*)> hashGuard(hash, [](void* h) { BCryptDestroyHash(h); });

    std::vector<uint8_t> buf(1 << 16);
    uint64_t size = 0;
    for (;;) {
        DWORD got = 0;
        if (!ReadFile(f.h, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) return unreadable(GetLastError());
        if (got == 0) break;
        st = BCryptHashData(hash, buf.data(), got, 0);
        if (!BCRYPT_SUCCESS(st)) return unreadable(static_cast<DWORD>(st));
        size += got;
    }
    uint8_t digest[32] = {};
    st = BCryptFinishHash(hash, digest, sizeof(digest), 0);
    if (!BCRYPT_SUCCESS(st)) return unreadable(static_cast<DWORD>(st));
    return std::to_wstring(size) + L" " + toHex(digest, sizeof(digest));
}

bool startsWithNoCase(std::wstring_view s, std::wstring_view prefix) {
    return s.size() >= prefix.size() && equalNoCase(s.substr(0, prefix.size()), prefix);
}

// Walks dir (scope-relative path rel) and records everything in it. prefix filters the top level
// only. Links are recorded and never followed, so the walk cannot leave the scope folder.
void walk(const FileScope& f, const std::wstring& dir, const std::wstring& rel, Snapshot& s) {
    WIN32_FIND_DATAW fd{};
    FindHandle find;
    find.h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr,
                              FIND_FIRST_EX_LARGE_FETCH);
    const auto failed = [&](DWORD code) {
        if (rel.empty())
            s.entries[{EntryKind::FolderRoot, f.label, f.prefix.empty() ? L"" : f.prefix + L"*"}] = unreadable(code);
        else
            s.entries[{EntryKind::Folder, f.label, rel}] = unreadable(code);
    };
    if (find.h == INVALID_HANDLE_VALUE) return failed(GetLastError());

    std::vector<std::wstring> folders;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        if (rel.empty() && !f.prefix.empty() && !startsWithNoCase(name, f.prefix)) continue;
        const std::wstring childRel = rel.empty() ? name : rel + L"\\" + name;
        const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        const Location at{isDir ? EntryKind::Folder : EntryKind::File, f.label, childRel};
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            s.entries[at] = linkState(fd.dwReserved0);  // dwReserved0 holds the reparse tag
        else if (isDir)
            folders.push_back(name);
        else
            s.entries[at] = fileState(dir + L"\\" + name);
    } while (FindNextFileW(find.h, &fd));
    const DWORD end = GetLastError();
    if (end != ERROR_NO_MORE_FILES) failed(end);

    for (const std::wstring& name : folders) {
        const std::wstring childRel = rel.empty() ? name : rel + L"\\" + name;
        s.entries[{EntryKind::Folder, f.label, childRel}] = L"present";
        walk(f, dir + L"\\" + name, childRel, s);
    }
}

void captureFiles(const FileScope& f, Snapshot& s) {
    const Location root{EntryKind::FolderRoot, f.label, f.prefix.empty() ? L"" : f.prefix + L"*"};
    if (f.dir.empty()) {
        s.entries[root] = unreadable(ERROR_PATH_NOT_FOUND);  // the known folder could not be resolved
        return;
    }
    const DWORD attr = GetFileAttributesW(f.dir.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) {
        const DWORD e = GetLastError();
        s.entries[root] = e == ERROR_FILE_NOT_FOUND || e == ERROR_PATH_NOT_FOUND ? std::wstring(L"absent") : unreadable(e);
        return;
    }
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        s.entries[root] = L"not a folder";
        return;
    }
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        // The scope folder is itself a link: record its tag and do not follow it.
        WIN32_FIND_DATAW fd{};
        FindHandle find;
        find.h = FindFirstFileExW(f.dir.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, 0);
        s.entries[root] = find.h == INVALID_HANDLE_VALUE ? unreadable(GetLastError()) : linkState(fd.dwReserved0);
        return;
    }
    s.entries[root] = L"present";
    walk(f, f.dir, L"", s);
}

// ---------------------------------------------------------------------------------------------
// Real services

struct ScHandle {
    SC_HANDLE h = nullptr;
    ~ScHandle() {
        if (h) CloseServiceHandle(h);
    }
};

// The query with its own error code: CloseServiceHandle in the handles' destructors may change
// GetLastError(), so the caller sets it only after every handle is closed.
std::optional<ServiceState> queryServiceHandles(std::wstring_view name, DWORD& error) {
    // Read-only: connect and query rights only.
    ScHandle scm;
    scm.h = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm.h) {
        error = GetLastError();
        return std::nullopt;
    }
    ScHandle svc;
    svc.h = OpenServiceW(scm.h, std::wstring(name).c_str(), SERVICE_QUERY_STATUS);
    if (!svc.h) {
        error = GetLastError();
        if (error != ERROR_SERVICE_DOES_NOT_EXIST) return std::nullopt;
        error = ERROR_SUCCESS;
        return ServiceState::NotInstalled;
    }
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(svc.h, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)) {
        error = GetLastError();
        return std::nullopt;
    }
    std::optional<ServiceState> st;
    switch (ssp.dwCurrentState) {
        case SERVICE_STOPPED: st = ServiceState::Stopped; break;
        case SERVICE_START_PENDING: st = ServiceState::StartPending; break;
        case SERVICE_STOP_PENDING: st = ServiceState::StopPending; break;
        case SERVICE_RUNNING: st = ServiceState::Running; break;
        case SERVICE_CONTINUE_PENDING: st = ServiceState::ContinuePending; break;
        case SERVICE_PAUSE_PENDING: st = ServiceState::PausePending; break;
        case SERVICE_PAUSED: st = ServiceState::Paused; break;
        default: break;
    }
    error = st ? ERROR_SUCCESS : ERROR_INVALID_DATA;
    return st;
}

std::optional<ServiceState> queryRealService(std::wstring_view name) {
    DWORD error = ERROR_SUCCESS;
    const std::optional<ServiceState> st = queryServiceHandles(name, error);
    SetLastError(error);
    return st;
}

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
    // The buffer must be freed even when the call fails.
    const std::unique_ptr<wchar_t, decltype(&CoTaskMemFree)> path(raw, &CoTaskMemFree);
    if (FAILED(hr) || !path || path.get()[0] == L'\0') return {};
    return path.get();
}

std::wstring braced(const GUID& g) {
    wchar_t buf[39] = {};
    return StringFromGUID2(g, buf, 39) == 39 ? std::wstring(buf) : std::wstring();
}

// ---------------------------------------------------------------------------------------------
// Diff text

// Control characters would break "one difference per line"; show them as \xNN.
std::wstring printable(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c < 0x20 || c == 0x7F) {
            wchar_t buf[8] = {};
            swprintf_s(buf, L"\\x%02X", static_cast<unsigned>(c));
            out += buf;
        } else {
            out += c;
        }
    }
    return out;
}

std::wstring describe(const Location& l) {
    switch (l.kind) {
        case EntryKind::Key: return L"key " + printable(l.where);
        case EntryKind::Value:
            return L"value " + printable(l.where) + L" " + (l.name.empty() ? L"(default)" : L"\"" + printable(l.name) + L"\"");
        case EntryKind::FolderRoot: return L"folder " + printable(l.where) + (l.name.empty() ? L"" : L"\\" + printable(l.name));
        case EntryKind::Folder: return L"folder " + printable(l.where) + L"\\" + printable(l.name);
        case EntryKind::File: return L"file " + printable(l.where) + L"\\" + printable(l.name);
        case EntryKind::Service: return L"service " + printable(l.where);
    }
    return L"?";
}

std::wstring typeName(DWORD type) {
    switch (type) {
        case REG_NONE: return L"REG_NONE";
        case REG_SZ: return L"REG_SZ";
        case REG_EXPAND_SZ: return L"REG_EXPAND_SZ";
        case REG_BINARY: return L"REG_BINARY";
        case REG_DWORD: return L"REG_DWORD";
        case REG_DWORD_BIG_ENDIAN: return L"REG_DWORD_BIG_ENDIAN";
        case REG_LINK: return L"REG_LINK";
        case REG_MULTI_SZ: return L"REG_MULTI_SZ";
        case REG_QWORD: return L"REG_QWORD";
        default: return L"type " + std::to_wstring(type);
    }
}

// The value as a person reads it. Strings keep every NUL visible (as \x00), so a value that
// differs only in its terminator still shows the difference.
std::wstring describeValue(std::wstring_view state) {
    const size_t space = state.find(L' ');
    uint64_t type = 0;
    std::vector<uint8_t> data;
    if (space == std::wstring_view::npos || !parseDecimal(state.substr(0, space), type) || type > MAXDWORD ||
        !fromHex(state.substr(space + 1), data))
        return std::wstring(state);
    const DWORD t = static_cast<DWORD>(type);
    std::wstring shown;
    if ((t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ) && data.size() % 2 == 0) {
        std::wstring text(data.size() / 2, L'\0');
        if (!data.empty()) std::memcpy(text.data(), data.data(), data.size());
        shown = L"\"" + printable(text) + L"\"";
    } else if (t == REG_DWORD && data.size() == 4) {
        DWORD v = 0;
        std::memcpy(&v, data.data(), 4);
        wchar_t buf[16] = {};
        swprintf_s(buf, L"0x%08X", v);
        shown = buf;
    } else if (t == REG_QWORD && data.size() == 8) {
        unsigned long long v = 0;
        std::memcpy(&v, data.data(), 8);
        wchar_t buf[24] = {};
        swprintf_s(buf, L"0x%016llX", v);
        shown = buf;
    } else if (data.empty()) {
        shown = L"(0 bytes)";
    } else {
        constexpr size_t kShown = 64;
        shown = L"hex " + toHex(data.data(), std::min(data.size(), kShown));
        if (data.size() > kShown) shown += L"... (" + std::to_wstring(data.size()) + L" bytes)";
    }
    return typeName(t) + L" " + shown;
}

std::wstring describeState(EntryKind kind, std::wstring_view state) {
    if (isUnreadable(state)) return std::wstring(state);
    if (kind == EntryKind::Value) return describeValue(state);
    if (kind == EntryKind::File && !isLinkState(state)) {
        const size_t space = state.find(L' ');
        if (space != std::wstring_view::npos)
            return std::wstring(state.substr(0, space)) + L" bytes, sha256 " + std::wstring(state.substr(space + 1));
    }
    return printable(state);
}

// ---------------------------------------------------------------------------------------------
// File format
//
//   OpenMic snapshot 1
//   <kind>\t<where>\t<name>\t<state>      one line per entry, in location order
//   end <entry count>
//
// UTF-8, '\n' line ends. Inside fields, control characters, '%' and UTF-16 surrogates are
// written as %XXXX (the UTF-16 code unit in hex), so every field is one line of valid UTF-8 and
// a lone surrogate in a registry name survives the round trip. The end line catches truncation.

constexpr char kHeader[] = "OpenMic snapshot 1";

const wchar_t* kindWord(EntryKind k) {
    switch (k) {
        case EntryKind::Key: return L"key";
        case EntryKind::Value: return L"value";
        case EntryKind::FolderRoot: return L"root";
        case EntryKind::Folder: return L"folder";
        case EntryKind::File: return L"file";
        case EntryKind::Service: return L"service";
    }
    return L"?";
}

std::optional<EntryKind> kindFromWord(std::wstring_view w) {
    for (int i = 0; i <= static_cast<int>(EntryKind::Service); ++i)
        if (w == kindWord(static_cast<EntryKind>(i))) return static_cast<EntryKind>(i);
    return std::nullopt;
}

bool needsEscape(wchar_t c) { return c < 0x20 || c == 0x7F || c == L'%' || (c >= 0xD800 && c <= 0xDFFF); }

void appendEscaped(std::wstring& out, std::wstring_view field) {
    for (wchar_t c : field) {
        if (needsEscape(c)) {
            wchar_t buf[8] = {};
            swprintf_s(buf, L"%%%04X", static_cast<unsigned>(c));
            out += buf;
        } else {
            out += c;
        }
    }
}

bool unescape(std::wstring_view field, std::wstring& out) {
    out.clear();
    for (size_t i = 0; i < field.size(); ++i) {
        const wchar_t c = field[i];
        if (c < 0x20 || c == 0x7F) return false;  // must have been escaped
        if (c != L'%') {
            out += c;
            continue;
        }
        if (field.size() - i < 5) return false;
        unsigned v = 0;
        for (size_t k = 1; k <= 4; ++k) {
            const int d = hexValue(field[i + k]);
            if (d < 0) return false;
            v = v * 16 + static_cast<unsigned>(d);
        }
        out += static_cast<wchar_t>(v);
        i += 4;
    }
    return true;
}

bool validState(EntryKind kind, std::wstring_view s) {
    if (isUnreadable(s)) return true;
    switch (kind) {
        case EntryKind::Key: return s == L"present" || s == L"absent";
        case EntryKind::FolderRoot: return s == L"present" || s == L"absent" || s == L"not a folder" || isLinkState(s);
        case EntryKind::Folder: return s == L"present" || isLinkState(s);
        case EntryKind::Service: return isServiceStateName(s);
        case EntryKind::Value: {
            const size_t space = s.find(L' ');
            uint64_t type = 0;
            std::vector<uint8_t> data;
            return space != std::wstring_view::npos && parseDecimal(s.substr(0, space), type) && type <= MAXDWORD &&
                   fromHex(s.substr(space + 1), data);
        }
        case EntryKind::File: {
            if (isLinkState(s)) return true;
            const size_t space = s.find(L' ');
            uint64_t size = 0;
            std::vector<uint8_t> digest;
            return space != std::wstring_view::npos && parseDecimal(s.substr(0, space), size) &&
                   fromHex(s.substr(space + 1), digest) && digest.size() == 32;
        }
    }
    return false;
}

std::string toUtf8(std::wstring_view w) {
    if (w.empty()) return {};
    if (w.size() > INT_MAX) return {};
    const int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                      nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr,
                        nullptr);
    return s;
}

std::optional<std::wstring> fromUtf8(std::string_view s) {
    if (s.empty()) return std::wstring();
    if (s.size() > INT_MAX) return std::nullopt;
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return std::nullopt;
    std::wstring w(static_cast<size_t>(n), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n) != n)
        return std::nullopt;
    return w;
}

std::vector<std::wstring_view> split(std::wstring_view s, wchar_t sep) {
    std::vector<std::wstring_view> parts;
    for (;;) {
        const size_t cut = s.find(sep);
        parts.push_back(s.substr(0, cut));
        if (cut == std::wstring_view::npos) return parts;
        s.remove_prefix(cut + 1);
    }
}

// Snapshots are a few megabytes at most; anything far larger is not one of ours.
constexpr uint64_t kMaxFileBytes = 1ull << 30;

std::optional<std::string> readWholeFile(const std::wstring& file) {
    Handle f;
    f.h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f.h == INVALID_HANDLE_VALUE) return std::nullopt;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f.h, &size) || size.QuadPart < 0 || static_cast<uint64_t>(size.QuadPart) > kMaxFileBytes)
        return std::nullopt;
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD got = 0;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(bytes.size() - done, 1u << 20));
        if (!ReadFile(f.h, bytes.data() + done, want, &got, nullptr) || got == 0) return std::nullopt;
        done += got;
    }
    return bytes;
}

std::optional<Snapshot> parse(std::string_view bytes) {
    const std::optional<std::wstring> text = fromUtf8(bytes);
    if (!text || text->empty() || text->back() != L'\n') return std::nullopt;
    std::vector<std::wstring_view> lines = split(std::wstring_view(*text).substr(0, text->size() - 1), L'\n');
    const std::optional<std::wstring> header = fromUtf8(kHeader);
    if (lines.size() < 2 || !header || lines.front() != *header) return std::nullopt;
    const std::wstring_view endLine = lines.back();
    uint64_t count = 0;
    if (!endLine.starts_with(L"end ") || !parseDecimal(endLine.substr(4), count) || count != lines.size() - 2)
        return std::nullopt;

    Snapshot s;
    for (size_t i = 1; i + 1 < lines.size(); ++i) {
        const std::vector<std::wstring_view> fields = split(lines[i], L'\t');
        if (fields.size() != 4) return std::nullopt;
        const std::optional<EntryKind> kind = kindFromWord(fields[0]);
        if (!kind) return std::nullopt;
        Location at{*kind, {}, {}};
        std::wstring state;
        if (!unescape(fields[1], at.where) || !unescape(fields[2], at.name) || !unescape(fields[3], state))
            return std::nullopt;
        if (at.where.empty() || !validState(*kind, state)) return std::nullopt;
        if (!s.entries.emplace(std::move(at), std::move(state)).second) return std::nullopt;  // duplicate
    }
    return s;
}

void writeStdout(std::wstring_view line) {
    const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (out == nullptr || out == INVALID_HANDLE_VALUE) return;  // no console and no redirect
    const std::wstring text = std::wstring(line) + L"\r\n";
    DWORD mode = 0, written = 0;
    if (GetConsoleMode(out, &mode)) {
        WriteConsoleW(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
        return;
    }
    // printable() already removed lone control characters; a lone surrogate (possible in a
    // registry name) cannot be UTF-8, so fall back to '?' for those lines only.
    std::string bytes = toUtf8(text);
    if (bytes.empty()) {
        std::wstring safe = text;
        for (auto& c : safe)
            if (c >= 0xD800 && c <= 0xDFFF) c = L'?';
        bytes = toUtf8(safe);
    }
    WriteFile(out, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
}

// Parts of the scope a snapshot did not see: anything unreadable, and a scope folder or folder
// that is a link and so was never walked. A file link is not listed: the link itself is the whole
// entry, and its tag is compared.
bool isUnseen(EntryKind kind, std::wstring_view state) {
    return isUnreadable(state) ||
           ((kind == EntryKind::FolderRoot || kind == EntryKind::Folder) && isLinkState(state));
}

constexpr wchar_t kOutOfScope[] =
    L"Not checked: Windows' own caches (Prefetch, AmCache, BAM), which note every program that runs.";

}  // namespace

SnapshotScope defaultScope() {
    SnapshotScope s;
    const std::wstring lfx = braced(common::CLSID_OpenMicLfx);
    const std::wstring sfx = braced(common::CLSID_OpenMicSfx);
    s.registry = {
        {Hive::HKLM, kCaptureEndpointsKey, L"FxProperties"},
        {Hive::HKLM, L"SOFTWARE\\Classes\\CLSID\\" + lfx, L""},
        {Hive::HKLM, L"SOFTWARE\\Classes\\CLSID\\" + sfx, L""},
        {Hive::HKLM, L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" + lfx, L""},
        {Hive::HKLM, L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\" + sfx, L""},
        {Hive::HKLM, kUninstallKey, L""},
        {Hive::HKLM, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", L""},
        {Hive::HKCU, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", L""},
    };

    // The vendor folder is the first component of the data folder, so the snapshot always covers
    // wherever OpenMic keeps its data.
    const std::wstring_view data(common::kDataSubdir);
    const std::wstring vendor(data.substr(0, data.find(L'\\')));
    const std::wstring programData = knownFolder(FOLDERID_ProgramData);
    const std::wstring programFiles = knownFolder(FOLDERID_ProgramFiles);
    s.files.push_back({L"%ProgramData%\\" + vendor, programData.empty() ? L"" : programData + L"\\" + vendor, L""});
    s.files.push_back({L"%ProgramFiles%\\" + vendor, programFiles.empty() ? L"" : programFiles + L"\\" + vendor, L""});
    // Uninstall finishes from a helper folder in Program Files itself ("OpenMic-uninstall-<n>",
    // installer.h), which deletes itself after the report: a later snapshot proves it is gone.
    s.files.push_back({L"%ProgramFiles%", programFiles, L"OpenMic"});
    // The Start menu and desktop shortcuts install makes (installer.h createShortcuts).
    s.files.push_back({L"%CommonPrograms%", knownFolder(FOLDERID_CommonPrograms), L"OpenMic"});
    s.files.push_back({L"%PublicDesktop%", knownFolder(FOLDERID_PublicDesktop), L"OpenMic"});
    wchar_t temp[MAX_PATH + 1] = {};
    const DWORD n = GetTempPathW(MAX_PATH + 1, temp);
    std::wstring tempDir = n > 0 && n <= MAX_PATH ? std::wstring(temp, n) : std::wstring();
    while (tempDir.size() > 3 && tempDir.back() == L'\\') tempDir.pop_back();
    s.files.push_back({L"%TEMP%", tempDir, L"OpenMic"});

    s.services = {L"audiosrv", L"AudioEndpointBuilder"};
    s.queryService = queryRealService;
    return s;
}

Snapshot take(IRegistry& hklm, IRegistry& hkcu, const SnapshotScope& scope) {
    Snapshot s;
    for (const RegScope& r : scope.registry) captureRegistry(r.hive == Hive::HKLM ? hklm : hkcu, r.hive, r, s);
    for (const FileScope& f : scope.files) captureFiles(f, s);
    for (const std::wstring& name : scope.services) {
        const Location at{EntryKind::Service, name, L""};
        if (!scope.queryService) {
            s.entries[at] = unreadable(ERROR_NOT_SUPPORTED);
            continue;
        }
        SetLastError(ERROR_SUCCESS);
        const std::optional<ServiceState> st = scope.queryService(name);
        s.entries[at] = st ? std::wstring(serviceStateName(*st)) : unreadable(GetLastError());
    }
    return s;
}

std::vector<std::wstring> unseen(const Snapshot& before, const Snapshot& after) {
    // One line per location and state; the same failure in both snapshots is listed once.
    std::map<Location, std::vector<std::wstring>> found;
    for (const Snapshot* s : {&before, &after})
        for (const auto& [at, state] : s->entries)
            if (isUnseen(at.kind, state)) {
                std::vector<std::wstring>& states = found[at];
                if (std::find(states.begin(), states.end(), state) == states.end()) states.push_back(state);
            }
    std::vector<std::wstring> lines;
    for (const auto& [at, states] : found)
        for (const std::wstring& state : states)
            lines.push_back(L"! unreadable " + describe(at) + L": " + describeState(at.kind, state));
    return lines;
}

std::vector<std::wstring> diff(const Snapshot& before, const Snapshot& after) {
    std::vector<std::wstring> lines;
    auto b = before.entries.begin();
    auto a = after.entries.begin();
    while (b != before.entries.end() || a != after.entries.end()) {
        if (a == after.entries.end() || (b != before.entries.end() && b->first < a->first)) {
            lines.push_back(L"- removed " + describe(b->first) + L": " + describeState(b->first.kind, b->second));
            ++b;
        } else if (b == before.entries.end() || a->first < b->first) {
            lines.push_back(L"+ added " + describe(a->first) + L": " + describeState(a->first.kind, a->second));
            ++a;
        } else {
            if (b->second != a->second)
                lines.push_back(L"~ changed " + describe(a->first) + L": " + describeState(b->first.kind, b->second) +
                                L" -> " + describeState(a->first.kind, a->second));
            ++b;
            ++a;
        }
    }
    return lines;
}

namespace {

bool containsNoCase(const std::wstring& s, const std::wstring& part) {
    if (part.empty() || s.size() < part.size()) return false;
    for (size_t at = 0; at + part.size() <= s.size(); ++at)
        if (CompareStringOrdinal(s.c_str() + at, int(part.size()), part.c_str(), int(part.size()), TRUE) == CSTR_EQUAL)
            return true;
    return false;
}

bool startsWithNoCase(const std::wstring& s, const std::wstring& prefix) {
    return s.size() >= prefix.size() &&
           CompareStringOrdinal(s.c_str(), int(prefix.size()), prefix.c_str(), int(prefix.size()), TRUE) == CSTR_EQUAL;
}

// A string as a REG_SZ value's bytes appear in a Value state: UTF-16LE, two hex digits a byte.
std::wstring utf16Hex(const std::wstring& text) {
    std::wstring hex;
    for (wchar_t c : text)
        for (int byte = 0; byte < 2; ++byte) {
            const unsigned v = (unsigned(c) >> (8 * byte)) & 0xFF;
            hex += kHexDigits[v >> 4];
            hex += kHexDigits[v & 0xF];
        }
    return hex;
}

bool holdsOurClsid(const std::wstring* state) {
    if (!state) return false;
    for (const GUID& g : {common::CLSID_OpenMicLfx, common::CLSID_OpenMicSfx}) {
        std::wstring b = braced(g), lower = b;
        for (wchar_t& c : lower) c = wchar_t(towlower(c));
        if (containsNoCase(*state, utf16Hex(b)) || containsNoCase(*state, utf16Hex(lower))) return true;
    }
    return false;
}

bool isOpenMics(const Location& at, const std::wstring* before, const std::wstring* after) {
    const std::wstring vendorData = L"%ProgramData%\\Galactrex", vendorProgram = L"%ProgramFiles%\\Galactrex";
    switch (at.kind) {
    case EntryKind::Service: return true;
    case EntryKind::Key:
    case EntryKind::Value:
        if (containsNoCase(at.where, braced(common::CLSID_OpenMicLfx)) || containsNoCase(at.where, braced(common::CLSID_OpenMicSfx)))
            return true;
        if (containsNoCase(at.where, kUninstallKey)) return true;
        if (at.kind == EntryKind::Value && containsNoCase(at.where, L"\\CurrentVersion\\Run") &&
            CompareStringOrdinal(at.name.c_str(), -1, kRunValueName, -1, TRUE) == CSTR_EQUAL)
            return true;
        return at.kind == EntryKind::Value && containsNoCase(at.where, L"\\FxProperties") &&
               (holdsOurClsid(before) || holdsOurClsid(after));
    case EntryKind::FolderRoot:
    case EntryKind::Folder:
    case EntryKind::File:
        if (at.where == vendorData || at.where == vendorProgram)
            return at.kind == EntryKind::FolderRoot || startsWithNoCase(at.name, L"OpenMic");
        // The scopes filtered to OpenMic* names: the uninstall helper, %TEMP%, the shortcuts.
        return true;
    }
    return false;
}

}  // namespace

JunkReport junkReport(const Snapshot& before, const Snapshot& after) {
    JunkReport r;
    // The folder scopes the first snapshot had: one added to the scope later has nothing to compare.
    std::set<std::wstring> covered;
    for (const auto& [at, state] : before.entries)
        if (at.kind == EntryKind::FolderRoot || at.kind == EntryKind::Folder || at.kind == EntryKind::File) covered.insert(at.where);
    auto put = [&](const Location& at, const std::wstring* b, const std::wstring* a, std::wstring line) {
        const bool files = at.kind == EntryKind::FolderRoot || at.kind == EntryKind::Folder || at.kind == EntryKind::File;
        const bool comparable = !files || covered.count(at.where) != 0;
        (comparable && isOpenMics(at, b, a) ? r.ours : r.others).push_back(std::move(line));
    };
    auto b = before.entries.begin();
    auto a = after.entries.begin();
    while (b != before.entries.end() || a != after.entries.end()) {
        if (a == after.entries.end() || (b != before.entries.end() && b->first < a->first)) {
            put(b->first, &b->second, nullptr, L"- removed " + describe(b->first) + L": " + describeState(b->first.kind, b->second));
            ++b;
        } else if (b == before.entries.end() || a->first < b->first) {
            put(a->first, nullptr, &a->second, L"+ added " + describe(a->first) + L": " + describeState(a->first.kind, a->second));
            ++a;
        } else {
            if (b->second != a->second)
                put(a->first, &b->second, &a->second,
                    L"~ changed " + describe(a->first) + L": " + describeState(b->first.kind, b->second) + L" -> " +
                        describeState(a->first.kind, a->second));
            ++b;
            ++a;
        }
    }
    // A vendor folder that appeared or stayed is OpenMic's only when nothing of anyone else's is
    // in it: with another Galactrex product there, the folder is that product's.
    for (const wchar_t* vendor : {L"%ProgramData%\\Galactrex", L"%ProgramFiles%\\Galactrex"}) {
        const std::wstring rootLine = describe({EntryKind::FolderRoot, vendor, L""});
        const bool shared = std::any_of(r.others.begin(), r.others.end(),
                                        [&](const std::wstring& l) { return l.find(vendor) != std::wstring::npos; });
        if (!shared) continue;
        for (auto it = r.ours.begin(); it != r.ours.end();)
            if (it->find(rootLine + L":") != std::wstring::npos) {  // the root itself, not a folder below it
                r.others.push_back(*it);
                it = r.ours.erase(it);
            } else {
                ++it;
            }
    }
    return r;
}

std::optional<std::string> encode(const Snapshot& snapshot) {
    try {
        std::string bytes = std::string(kHeader) + "\n";
        std::wstring line;
        for (const auto& [at, state] : snapshot.entries) {
            line = kindWord(at.kind);
            line += L'\t';
            appendEscaped(line, at.where);
            line += L'\t';
            appendEscaped(line, at.name);
            line += L'\t';
            appendEscaped(line, state);
            line += L'\n';
            // Escaping leaves only valid UTF-16 behind, so the conversion cannot fail.
            bytes += toUtf8(line);
        }
        bytes += "end " + std::to_string(snapshot.entries.size()) + "\n";
        return bytes;
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    }
}

std::optional<Snapshot> decode(std::string_view bytes) {
    try {
        return parse(bytes);
    } catch (...) {
        return std::nullopt;
    }
}

bool save(const Snapshot& snapshot, const std::wstring& file) {
    std::optional<std::string> encoded = encode(snapshot);
    if (!encoded) {
        SetLastError(ERROR_NOT_ENOUGH_MEMORY);
        return false;
    }
    const std::string& bytes = *encoded;
    if (bytes.size() > MAXDWORD) {
        SetLastError(ERROR_FILE_TOO_LARGE);
        return false;
    }
    Handle f;
    f.h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f.h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    if (!WriteFile(f.h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr)) return false;
    if (written != bytes.size()) {
        SetLastError(ERROR_WRITE_FAULT);
        return false;
    }
    SetLastError(ERROR_SUCCESS);
    return true;
}

std::optional<Snapshot> load(const std::wstring& file) {
    try {
        const std::optional<std::string> bytes = readWholeFile(file);
        if (!bytes) return std::nullopt;
        return parse(*bytes);
    } catch (...) {
        return std::nullopt;
    }
}

int runSnapshotCli(int argc, wchar_t** argv, IRegistry& hklm, IRegistry& hkcu, const SnapshotScope& scope,
                   const std::function<void(std::wstring_view line)>& out) {
    try {
        const std::wstring cmd = argc >= 2 && argv && argv[1] ? argv[1] : L"";
        if (cmd == L"--snapshot" && argc == 3 && argv[2]) {
            const std::wstring file = argv[2];
            const Snapshot s = take(hklm, hkcu, scope);
            if (!save(s, file)) {
                out(L"Could not write " + file + L" (error " + std::to_wstring(GetLastError()) + L").");
                return 2;
            }
            out(L"Saved " + std::to_wstring(s.entries.size()) + L" entries to " + file + L" (" +
                std::to_wstring(unseen(s, s).size()) + L" unreadable).");
            return 0;
        }
        if (cmd == L"--junkdiff" && argc == 4 && argv[2] && argv[3]) {
            std::optional<Snapshot> snaps[2];
            for (int i = 0; i < 2; ++i) {
                snaps[i] = load(argv[2 + i]);
                if (!snaps[i]) {
                    out(L"Could not read " + std::wstring(argv[2 + i]) + L" as an OpenMic snapshot.");
                    return 2;
                }
            }
            const std::vector<std::wstring> lines = diff(*snaps[0], *snaps[1]);
            const std::vector<std::wstring> blind = unseen(*snaps[0], *snaps[1]);
            for (const std::wstring& l : lines) out(l);
            for (const std::wstring& l : blind) out(l);
            std::wstring summary = lines.empty() ? std::wstring(L"No differences")
                                                 : std::to_wstring(lines.size()) +
                                                       (lines.size() == 1 ? L" difference" : L" differences");
            if (!blind.empty())
                summary += L", and " + std::to_wstring(blind.size()) +
                           (blind.size() == 1 ? L" part was" : L" parts were") + L" not read, so they prove nothing";
            out(summary + L".");
            out(kOutOfScope);
            if (!lines.empty()) return 1;
            return blind.empty() ? 0 : 3;
        }
        out(L"Usage: OpenMic.exe --snapshot <file>");
        out(L"       OpenMic.exe --junkdiff <before> <after>");
        return 2;
    } catch (const std::exception&) {
        out(L"Snapshot failed: out of memory or an unexpected error.");
        return 2;
    }
}

int runSnapshotCli(int argc, wchar_t** argv) {
    const std::unique_ptr<IRegistry> hklm = win32Registry(HKEY_LOCAL_MACHINE);
    const std::unique_ptr<IRegistry> hkcu = win32Registry(HKEY_CURRENT_USER);
    if (!hklm || !hkcu) return 2;
    return runSnapshotCli(argc, argv, *hklm, *hkcu, defaultScope(), writeStdout);
}

}  // namespace om::install
