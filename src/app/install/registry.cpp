#include "app/install/registry.h"

#include <winternl.h>

#include <algorithm>
#include <climits>
#include <iterator>
#include <utility>

namespace om::install {

namespace {

// Key paths: L"" (the root) or non-empty components joined by single '\'. No NUL anywhere.
bool validKeyPath(std::wstring_view key) {
    if (key.find(L'\0') != std::wstring_view::npos) return false;
    if (key.empty()) return true;
    if (key.front() == L'\\' || key.back() == L'\\') return false;
    return key.find(L"\\\\") == std::wstring_view::npos;
}

bool validValueName(std::wstring_view name) { return name.find(L'\0') == std::wstring_view::npos; }

// Sets the call's final status; returns whether it is success, for one-line returns.
bool finish(DWORD status) {
    SetLastError(status);
    return status == ERROR_SUCCESS;
}

bool equalNoCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size() || a.size() > INT_MAX) return false;
    if (a.empty()) return true;  // the default value's name; never hand the API a null pointer
    // Ordinal, case-insensitive: how the registry itself compares names.
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

// ---------------------------------------------------------------------------------------------
// Real registry

class Key {
public:
    Key() = default;
    ~Key() {
        if (h_) RegCloseKey(h_);
    }
    Key(const Key&) = delete;
    Key& operator=(const Key&) = delete;
    Key(Key&& o) noexcept : h_(std::exchange(o.h_, nullptr)) {}
    Key& operator=(Key&& o) noexcept {
        if (this != &o) {
            if (h_) RegCloseKey(h_);
            h_ = std::exchange(o.h_, nullptr);
        }
        return *this;
    }
    HKEY* out() { return &h_; }
    HKEY get() const { return h_; }

private:
    HKEY h_ = nullptr;
};

// Names of h's subkeys or values. Retries one index with the largest buffer the registry allows
// (value names 16383 chars, key names 255) when a longer name appears mid-enumeration.
LSTATUS enumerateNames(HKEY h, bool keys, std::vector<std::wstring>& out) {
    out.clear();
    DWORD maxKey = 0, maxValue = 0;
    LSTATUS st = RegQueryInfoKeyW(h, nullptr, nullptr, nullptr, nullptr, &maxKey, nullptr, nullptr, &maxValue,
                                  nullptr, nullptr, nullptr);
    if (st != ERROR_SUCCESS) return st;
    std::vector<wchar_t> buf((keys ? maxKey : maxValue) + 1);
    for (DWORD i = 0;;) {
        DWORD len = static_cast<DWORD>(buf.size());
        st = keys ? RegEnumKeyExW(h, i, buf.data(), &len, nullptr, nullptr, nullptr, nullptr)
                  : RegEnumValueW(h, i, buf.data(), &len, nullptr, nullptr, nullptr, nullptr);
        if (st == ERROR_NO_MORE_ITEMS) return ERROR_SUCCESS;
        if (st == ERROR_MORE_DATA && buf.size() < 32768) {
            buf.resize(32768);
            continue;
        }
        if (st != ERROR_SUCCESS) return st;
        out.emplace_back(buf.data(), len);
        ++i;
    }
}

// A registry symbolic link is a key created with REG_OPTION_CREATE_LINK whose target sits in its
// REG_LINK value "SymbolicLinkValue"; h must have been opened with REG_OPTION_OPEN_LINK, or the
// open would already have landed on the target. ERROR_SUCCESS when h is not a link. A plain key
// that merely carries such a value is treated as a link too: refusing is the safe mistake.
LSTATUS checkNotLink(HKEY h) {
    DWORD type = REG_NONE;
    const LSTATUS st = RegQueryValueExW(h, L"SymbolicLinkValue", nullptr, &type, nullptr, nullptr);
    if (st == ERROR_FILE_NOT_FOUND) return ERROR_SUCCESS;
    if (st != ERROR_SUCCESS && st != ERROR_MORE_DATA) return st;
    return type == REG_LINK ? ERROR_REPARSE_POINT_ENCOUNTERED : ERROR_SUCCESS;
}

// Opens parent\name itself (never a link's target) and refuses links.
LSTATUS openNoFollow(HKEY parent, const std::wstring& name, REGSAM sam, Key& out) {
    Key k;
    LSTATUS st = RegOpenKeyExW(parent, name.c_str(), REG_OPTION_OPEN_LINK, sam | KEY_QUERY_VALUE, k.out());
    if (st == ERROR_SUCCESS) st = checkNotLink(k.get());
    if (st == ERROR_SUCCESS) out = std::move(k);
    return st;
}

constexpr REGSAM kTreeRights = DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE;

// Fails with ERROR_REPARSE_POINT_ENCOUNTERED when any key below h is a link.
LSTATUS scanForLinks(HKEY h) {
    std::vector<std::wstring> names;
    LSTATUS st = enumerateNames(h, true, names);
    if (st != ERROR_SUCCESS) return st;
    for (const std::wstring& name : names) {
        Key child;
        st = openNoFollow(h, name, kTreeRights, child);
        if (st == ERROR_FILE_NOT_FOUND) continue;  // deleted meanwhile
        if (st == ERROR_SUCCESS) st = scanForLinks(child.get());
        if (st != ERROR_SUCCESS) return st;
    }
    return ERROR_SUCCESS;
}

// Deletes the key open in h itself. RegDeleteKeyW(h, L"") would re-open the key by an empty name,
// and on a link handle that reaches for the link's target (or fails when it has none yet), so the
// key is deleted through the handle with NtDeleteKey. The SDK declares no NtDeleteKey; its one
// HANDLE argument and NTSTATUS result are as the WDK documents ZwDeleteKey. Missing: fail closed.
LSTATUS deleteByHandle(HKEY h) {
    using NtDeleteKeyFn = LONG(NTAPI*)(HANDLE);
    static const auto ntDeleteKey = [] {
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const FARPROC proc = ntdll ? GetProcAddress(ntdll, "NtDeleteKey") : nullptr;
        return reinterpret_cast<NtDeleteKeyFn>(reinterpret_cast<void*>(proc));
    }();
    if (!ntDeleteKey) return ERROR_PROC_NOT_FOUND;
    const LONG status = ntDeleteKey(h);
    return status >= 0 ? ERROR_SUCCESS : static_cast<LSTATUS>(RtlNtStatusToDosError(status));
}

// Sets a value to exactly these bytes. RegSetValueExW looks past an unterminated string's data and
// stores a NUL it finds there as part of the value, so what lands in the registry would depend on
// the caller's heap; NtSetValueKey (as the WDK documents ZwSetValueKey: key handle, value name,
// title index 0, type, data, size) stores the bytes given. Missing: fail closed.
LSTATUS setExactly(HKEY h, const std::wstring& name, DWORD type, const void* data, DWORD size) {
    using NtSetValueKeyFn = LONG(NTAPI*)(HANDLE, PUNICODE_STRING, ULONG, ULONG, PVOID, ULONG);
    static const auto ntSetValueKey = [] {
        const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        const FARPROC proc = ntdll ? GetProcAddress(ntdll, "NtSetValueKey") : nullptr;
        return reinterpret_cast<NtSetValueKeyFn>(reinterpret_cast<void*>(proc));
    }();
    if (!ntSetValueKey) return ERROR_PROC_NOT_FOUND;
    if (name.size() * sizeof(wchar_t) > 0xFFFE) return ERROR_INVALID_PARAMETER;
    UNICODE_STRING n{USHORT(name.size() * sizeof(wchar_t)), USHORT(name.size() * sizeof(wchar_t)),
                     const_cast<wchar_t*>(name.c_str())};
    const LONG status = ntSetValueKey(h, &n, 0, type, const_cast<void*>(data), size);
    return status >= 0 ? ERROR_SUCCESS : static_cast<LSTATUS>(RtlNtStatusToDosError(status));
}

// Deletes h's key after its subkeys. Every key is opened without following links and checked, and
// each is deleted through its own handle, so a key that turns into a link after the check is
// deleted as the link itself; its target is never reached.
LSTATUS deleteKeyAndBelow(HKEY h) {
    std::vector<std::wstring> names;
    LSTATUS st = enumerateNames(h, true, names);
    if (st != ERROR_SUCCESS) return st;
    for (const std::wstring& name : names) {
        Key child;
        st = openNoFollow(h, name, kTreeRights, child);
        if (st == ERROR_FILE_NOT_FOUND) continue;
        if (st == ERROR_SUCCESS) st = deleteKeyAndBelow(child.get());
        if (st != ERROR_SUCCESS) return st;
    }
    return deleteByHandle(h);
}

// Enables SeBackupPrivilege and SeRestorePrivilege on the process token for one call and puts
// their earlier state back afterwards. Both, so a key opened with REG_OPTION_BACKUP_RESTORE carries
// KEY_READ (backup) as well as KEY_WRITE and DELETE (restore): one handle is checked and deleted.
// The token is the process's, which is fine for the installer: it runs these calls on one thread.
class BackupRestorePrivileges {
public:
    BackupRestorePrivileges() {
        if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token_)) {
            token_ = nullptr;
            status_ = GetLastError();
            return;
        }
        Privileges want{};
        want.count = 2;
        if (!LookupPrivilegeValueW(nullptr, SE_BACKUP_NAME, &want.p[0].Luid) ||
            !LookupPrivilegeValueW(nullptr, SE_RESTORE_NAME, &want.p[1].Luid)) {
            status_ = GetLastError();
            return;
        }
        want.p[0].Attributes = want.p[1].Attributes = SE_PRIVILEGE_ENABLED;
        DWORD size = 0;
        if (!AdjustTokenPrivileges(token_, FALSE, want.get(), sizeof(previous_), previous_.get(), &size)) {
            status_ = GetLastError();
            return;
        }
        adjusted_ = true;
        // Success with ERROR_NOT_ALL_ASSIGNED: the token does not hold one of them.
        status_ = GetLastError() == ERROR_NOT_ALL_ASSIGNED ? ERROR_PRIVILEGE_NOT_HELD : ERROR_SUCCESS;
    }
    // Runs after the call has set its final status, which it must not overwrite.
    ~BackupRestorePrivileges() {
        const DWORD status = GetLastError();
        if (adjusted_) AdjustTokenPrivileges(token_, FALSE, previous_.get(), 0, nullptr, nullptr);
        if (token_) CloseHandle(token_);
        SetLastError(status);
    }
    BackupRestorePrivileges(const BackupRestorePrivileges&) = delete;
    BackupRestorePrivileges& operator=(const BackupRestorePrivileges&) = delete;
    DWORD status() const { return status_; }

private:
    // TOKEN_PRIVILEGES with room for two entries.
    struct Privileges {
        DWORD count;
        LUID_AND_ATTRIBUTES p[2];
        TOKEN_PRIVILEGES* get() { return reinterpret_cast<TOKEN_PRIVILEGES*>(this); }
    };
    HANDLE token_ = nullptr;
    Privileges previous_{};
    bool adjusted_ = false;
    DWORD status_ = ERROR_SUCCESS;
};

// key split at its last '\': both parts non-empty, or false.
bool splitParent(std::wstring_view key, std::wstring& parent, std::wstring& leaf) {
    const size_t cut = key.rfind(L'\\');
    if (key.empty() || !validKeyPath(key) || cut == std::wstring_view::npos) return false;
    parent.assign(key.substr(0, cut));
    leaf.assign(key.substr(cut + 1));
    return true;
}

class Win32Registry final : public IRegistry {
public:
    explicit Win32Registry(HKEY root) : root_(root) {}

    std::optional<RegValue> get(std::wstring_view key, std::wstring_view name) override {
        if (!validKeyPath(key) || !validValueName(name)) return finish(ERROR_INVALID_PARAMETER), std::nullopt;
        Key k;
        LSTATUS st = RegOpenKeyExW(root_, std::wstring(key).c_str(), 0, KEY_READ, k.out());
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st)), std::nullopt;
        const std::wstring n(name);
        RegValue v{REG_NONE, {}};
        // The value can grow between the size query and the read; retry until the read fits.
        for (;;) {
            DWORD size = static_cast<DWORD>(v.data.size());
            st = RegQueryValueExW(k.get(), n.c_str(), nullptr, &v.type, v.data.empty() ? nullptr : v.data.data(), &size);
            if (st == ERROR_SUCCESS && (!v.data.empty() || size == 0)) {
                v.data.resize(size);
                break;
            }
            if (st != ERROR_SUCCESS && st != ERROR_MORE_DATA) return finish(static_cast<DWORD>(st)), std::nullopt;
            v.data.resize(std::max<DWORD>(size, 1));
        }
        finish(ERROR_SUCCESS);
        return v;
    }

    bool set(std::wstring_view key, std::wstring_view name, const RegValue& v) override {
        if (!validKeyPath(key) || !validValueName(name) || v.data.size() > MAXDWORD)
            return finish(ERROR_INVALID_PARAMETER);
        // Exactly these rights: that is the call proven on FxProperties.
        Key k;
        LSTATUS st = RegOpenKeyExW(root_, std::wstring(key).c_str(), 0, KEY_SET_VALUE | KEY_QUERY_VALUE, k.out());
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        st = setExactly(k.get(), std::wstring(name), v.type, v.data.empty() ? nullptr : v.data.data(),
                        static_cast<DWORD>(v.data.size()));
        return finish(static_cast<DWORD>(st));
    }

    bool del(std::wstring_view key, std::wstring_view name) override {
        if (!validKeyPath(key) || !validValueName(name)) return finish(ERROR_INVALID_PARAMETER);
        Key k;
        LSTATUS st = RegOpenKeyExW(root_, std::wstring(key).c_str(), 0, KEY_SET_VALUE | KEY_QUERY_VALUE, k.out());
        if (st == ERROR_SUCCESS) st = RegDeleteValueW(k.get(), std::wstring(name).c_str());
        return finish(static_cast<DWORD>(st));
    }

    bool createKey(std::wstring_view key) override {
        if (!validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER);
        Key k;
        return finish(static_cast<DWORD>(RegCreateKeyExW(root_, std::wstring(key).c_str(), 0, nullptr,
                                                          REG_OPTION_NON_VOLATILE, KEY_QUERY_VALUE, nullptr, k.out(),
                                                          nullptr)));
    }

    std::vector<std::wstring> valueNames(std::wstring_view key) override { return enumerate(key, false); }

    std::vector<std::wstring> subkeys(std::wstring_view key) override { return enumerate(key, true); }

    bool deleteTree(std::wstring_view key) override {
        if (key.empty() || !validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER);
        // Walk one component at a time: REG_OPTION_OPEN_LINK only covers the last component of a
        // path, so opening the whole path at once would silently follow a link on the way.
        Key cur;
        for (std::wstring_view rest = key;;) {
            const size_t cut = rest.find(L'\\');
            const std::wstring part(rest.substr(0, cut));
            const bool last = cut == std::wstring_view::npos;
            Key next;
            const LSTATUS st = openNoFollow(cur.get() ? cur.get() : root_, part, last ? kTreeRights : KEY_QUERY_VALUE, next);
            if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
            cur = std::move(next);
            if (last) break;
            rest.remove_prefix(cut + 1);
        }
        LSTATUS st = scanForLinks(cur.get());
        if (st == ERROR_SUCCESS) st = deleteKeyAndBelow(cur.get());
        return finish(static_cast<DWORD>(st));
    }

    bool createKeyAsRestore(std::wstring_view key) override {
        std::wstring parentPath, leaf;
        if (!splitParent(key, parentPath, leaf)) return finish(ERROR_INVALID_PARAMETER);
        // Opened first and without the privileges: a missing parent is never created.
        Key parent;
        LSTATUS st = RegOpenKeyExW(root_, parentPath.c_str(), 0, KEY_READ, parent.out());
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        const BackupRestorePrivileges privileges;
        if (privileges.status() != ERROR_SUCCESS) return finish(privileges.status());
        Key k;
        DWORD disposition = 0;
        st = RegCreateKeyExW(parent.get(), leaf.c_str(), 0, nullptr, REG_OPTION_BACKUP_RESTORE, KEY_QUERY_VALUE, nullptr,
                             k.out(), &disposition);
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        return finish(disposition == REG_CREATED_NEW_KEY ? ERROR_SUCCESS : ERROR_ALREADY_EXISTS);
    }

    bool deleteEmptyKeyAsRestore(std::wstring_view key) override {
        std::wstring parentPath, leaf;
        if (!splitParent(key, parentPath, leaf)) return finish(ERROR_INVALID_PARAMETER);
        Key parent;
        LSTATUS st = RegOpenKeyExW(root_, parentPath.c_str(), 0, KEY_READ, parent.out());
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        // A REG_OPTION_BACKUP_RESTORE open follows links, so the key is checked as itself first.
        Key self;
        st = openNoFollow(parent.get(), leaf, KEY_READ, self);
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        const BackupRestorePrivileges privileges;
        if (privileges.status() != ERROR_SUCCESS) return finish(privileges.status());
        Key k;
        DWORD disposition = 0;
        st = RegCreateKeyExW(parent.get(), leaf.c_str(), 0, nullptr, REG_OPTION_BACKUP_RESTORE, KEY_READ | DELETE, nullptr,
                             k.out(), &disposition);
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        if (disposition == REG_CREATED_NEW_KEY) {
            // Gone since the check: the open made a new one, which goes again.
            deleteByHandle(k.get());
            return finish(ERROR_FILE_NOT_FOUND);
        }
        DWORD subkeys = 0, values = 0;
        st = RegQueryInfoKeyW(k.get(), nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, &values, nullptr, nullptr,
                              nullptr, nullptr);
        if (st != ERROR_SUCCESS) return finish(static_cast<DWORD>(st));
        if (subkeys != 0 || values != 0) return finish(ERROR_DIR_NOT_EMPTY);
        return finish(static_cast<DWORD>(deleteByHandle(k.get())));
    }

private:
    std::vector<std::wstring> enumerate(std::wstring_view key, bool keys) {
        if (!validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER), std::vector<std::wstring>{};
        Key k;
        LSTATUS st = RegOpenKeyExW(root_, std::wstring(key).c_str(), 0, KEY_READ, k.out());
        std::vector<std::wstring> out;
        if (st == ERROR_SUCCESS) st = enumerateNames(k.get(), keys, out);
        if (st != ERROR_SUCCESS) out.clear();
        finish(static_cast<DWORD>(st));
        return out;
    }

    HKEY root_;
};

// ---------------------------------------------------------------------------------------------
// In-memory registry

class FakeRegistry final : public IRegistry {
public:
    std::optional<RegValue> get(std::wstring_view key, std::wstring_view name) override {
        if (!validKeyPath(key) || !validValueName(name)) return finish(ERROR_INVALID_PARAMETER), std::nullopt;
        const Node* n = find(key);
        if (!n) return finish(ERROR_FILE_NOT_FOUND), std::nullopt;
        const auto it = findValue(*n, name);
        if (it == n->values.end()) return finish(ERROR_FILE_NOT_FOUND), std::nullopt;
        RegValue v = it->second;
        finish(ERROR_SUCCESS);
        return v;
    }

    bool set(std::wstring_view key, std::wstring_view name, const RegValue& v) override {
        if (!validKeyPath(key) || !validValueName(name) || v.data.size() > MAXDWORD)
            return finish(ERROR_INVALID_PARAMETER);
        Node* n = find(key);
        if (!n) return finish(ERROR_FILE_NOT_FOUND);
        const auto it = findValue(*n, name);
        if (it == n->values.end())
            n->values.emplace_back(std::wstring(name), v);
        else
            it->second = v;  // keeps the name's original spelling, as the registry does
        return finish(ERROR_SUCCESS);
    }

    bool createKey(std::wstring_view key) override {
        if (!validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER);
        Node* n = &root_;
        forEachComponent(key, [&](std::wstring_view part) {
            auto it = findChild(*n, part);
            if (it == n->children.end()) {
                n->children.emplace_back(std::wstring(part), std::make_unique<Node>());
                it = std::prev(n->children.end());
            }
            n = it->second.get();
        });
        return finish(ERROR_SUCCESS);
    }

    bool del(std::wstring_view key, std::wstring_view name) override {
        if (!validKeyPath(key) || !validValueName(name)) return finish(ERROR_INVALID_PARAMETER);
        Node* n = find(key);
        if (!n) return finish(ERROR_FILE_NOT_FOUND);
        const auto it = findValue(*n, name);
        if (it == n->values.end()) return finish(ERROR_FILE_NOT_FOUND);
        n->values.erase(it);
        return finish(ERROR_SUCCESS);
    }

    std::vector<std::wstring> valueNames(std::wstring_view key) override {
        if (!validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER), std::vector<std::wstring>{};
        const Node* n = find(key);
        if (!n) return finish(ERROR_FILE_NOT_FOUND), std::vector<std::wstring>{};
        std::vector<std::wstring> out;
        for (const auto& [name, v] : n->values) out.push_back(name);
        finish(ERROR_SUCCESS);
        return out;
    }

    std::vector<std::wstring> subkeys(std::wstring_view key) override {
        if (!validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER), std::vector<std::wstring>{};
        const Node* n = find(key);
        if (!n) return finish(ERROR_FILE_NOT_FOUND), std::vector<std::wstring>{};
        std::vector<std::wstring> out;
        for (const auto& [name, child] : n->children) out.push_back(name);
        finish(ERROR_SUCCESS);
        return out;
    }

    bool deleteTree(std::wstring_view key) override {
        if (key.empty() || !validKeyPath(key)) return finish(ERROR_INVALID_PARAMETER);
        const size_t cut = key.rfind(L'\\');
        Node* parent = cut == std::wstring_view::npos ? &root_ : find(key.substr(0, cut));
        const std::wstring_view leaf = cut == std::wstring_view::npos ? key : key.substr(cut + 1);
        if (!parent) return finish(ERROR_FILE_NOT_FOUND);
        const auto it = findChild(*parent, leaf);
        if (it == parent->children.end()) return finish(ERROR_FILE_NOT_FOUND);
        parent->children.erase(it);
        return finish(ERROR_SUCCESS);
    }

    bool createKeyAsRestore(std::wstring_view key) override {
        std::wstring parentPath, leaf;
        if (!splitParent(key, parentPath, leaf)) return finish(ERROR_INVALID_PARAMETER);
        Node* parent = find(parentPath);
        if (!parent) return finish(ERROR_FILE_NOT_FOUND);
        if (findChild(*parent, leaf) != parent->children.end()) return finish(ERROR_ALREADY_EXISTS);
        parent->children.emplace_back(leaf, std::make_unique<Node>());
        return finish(ERROR_SUCCESS);
    }

    bool deleteEmptyKeyAsRestore(std::wstring_view key) override {
        std::wstring parentPath, leaf;
        if (!splitParent(key, parentPath, leaf)) return finish(ERROR_INVALID_PARAMETER);
        Node* parent = find(parentPath);
        if (!parent) return finish(ERROR_FILE_NOT_FOUND);
        const auto it = findChild(*parent, leaf);
        if (it == parent->children.end()) return finish(ERROR_FILE_NOT_FOUND);
        if (!it->second->values.empty() || !it->second->children.empty()) return finish(ERROR_DIR_NOT_EMPTY);
        parent->children.erase(it);
        return finish(ERROR_SUCCESS);
    }

private:
    struct Node {
        std::vector<std::pair<std::wstring, RegValue>> values;
        std::vector<std::pair<std::wstring, std::unique_ptr<Node>>> children;
    };

    template <class F>
    static void forEachComponent(std::wstring_view key, F&& f) {
        while (!key.empty()) {
            const size_t cut = key.find(L'\\');
            f(key.substr(0, cut));
            if (cut == std::wstring_view::npos) break;
            key.remove_prefix(cut + 1);
        }
    }

    static auto findValue(const Node& n, std::wstring_view name) {
        return std::find_if(n.values.begin(), n.values.end(), [&](const auto& p) { return equalNoCase(p.first, name); });
    }
    static auto findValue(Node& n, std::wstring_view name) {
        return std::find_if(n.values.begin(), n.values.end(), [&](const auto& p) { return equalNoCase(p.first, name); });
    }
    static auto findChild(Node& n, std::wstring_view name) {
        return std::find_if(n.children.begin(), n.children.end(),
                            [&](const auto& p) { return equalNoCase(p.first, name); });
    }

    Node* find(std::wstring_view key) {
        Node* n = &root_;
        forEachComponent(key, [&](std::wstring_view part) {
            if (!n) return;
            const auto it = findChild(*n, part);
            n = it == n->children.end() ? nullptr : it->second.get();
        });
        return n;
    }

    Node root_;
};

}  // namespace

std::unique_ptr<IRegistry> win32Registry(HKEY root) {
    if (!root) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return nullptr;
    }
    return std::make_unique<Win32Registry>(root);
}

std::unique_ptr<IRegistry> fakeRegistry() { return std::make_unique<FakeRegistry>(); }

}  // namespace om::install
