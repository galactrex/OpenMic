#pragma once
// A narrow registry interface so the installer's logic runs against an in-memory fake in tests
// and against the real registry (one root key) in the app.
//
// Contract shared by every implementation:
// - Key paths are relative to the implementation's root, components separated by one '\'.
//   L"" names the root itself. A leading, trailing or doubled '\', or an embedded NUL in a key
//   path or value name, is refused with ERROR_INVALID_PARAMETER: the Win32 API would silently
//   truncate at a NUL, so "Software\0..." could otherwise name (and deleteTree) a parent key.
// - Key and value names compare case-insensitively, as in the real registry. L"" as a value
//   name is the key's default value.
// - Every call ends by setting GetLastError(): ERROR_SUCCESS on success, ERROR_FILE_NOT_FOUND
//   when the key or value does not exist, otherwise the failure code. Callers need this to tell
//   "absent" from "could not read" (for example ERROR_ACCESS_DENIED), since both return empty.
// - Value data is stored and returned byte for byte: nothing adds or strips a string
//   terminator, so a backup restores exactly what was there.
#include <windows.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace om::install {

struct RegValue {
    DWORD type;
    std::vector<uint8_t> data;
    bool operator==(const RegValue&) const = default;
};

struct IRegistry {
    virtual ~IRegistry() = default;
    // nullopt when the key or value is missing or unreadable (see GetLastError()).
    virtual std::optional<RegValue> get(std::wstring_view key, std::wstring_view name) = 0;
    // Replaces the value's type and data. Never creates a key: a missing key fails with
    // ERROR_FILE_NOT_FOUND, so a value aimed at an endpoint's FxProperties cannot conjure up
    // keys for a device or path that is not there.
    virtual bool set(std::wstring_view key, std::wstring_view name, const RegValue&) = 0;
    // Creates the key and any missing parents; succeeds when it already exists (L"" included).
    virtual bool createKey(std::wstring_view key) = 0;
    // False with ERROR_FILE_NOT_FOUND when the key or the value does not exist.
    virtual bool del(std::wstring_view key, std::wstring_view name) = 0;
    // Order is whatever the store reports; empty on a missing key (ERROR_FILE_NOT_FOUND) or a
    // failure as well as for a key with no values (ERROR_SUCCESS).
    virtual std::vector<std::wstring> valueNames(std::wstring_view key) = 0;
    virtual std::vector<std::wstring> subkeys(std::wstring_view key) = 0;
    // Deletes the key with all its values and subkeys. Refuses L"" (the root) with
    // ERROR_INVALID_PARAMETER; false with ERROR_FILE_NOT_FOUND when the key does not exist.
    // Never follows a registry symbolic link: when the key, any key on the path to it or any key
    // below it is a link when the call starts, nothing is deleted and the call fails with
    // ERROR_REPARSE_POINT_ENCOUNTERED. Each key is deleted through its own handle, so a key made
    // into a link while the call runs is deleted as the link itself, never its target. The
    // installer runs elevated on HKLM, where a followed link could delete someone else's tree.
    virtual bool deleteTree(std::wstring_view key) = 0;

    // Creates key's last component below a parent that must already exist, past the parent's
    // ACL: on an audio endpoint key administrators may not create subkeys, so Windows 10's
    // endpoints without FxProperties need SeRestorePrivilege. The new key inherits the parent's
    // ACEs, as Windows' own FxProperties keys do. Fails with ERROR_ALREADY_EXISTS when the key is
    // there (nothing changes), ERROR_FILE_NOT_FOUND when the parent is missing, and
    // ERROR_PRIVILEGE_NOT_HELD when the caller cannot enable the privilege.
    virtual bool createKeyAsRestore(std::wstring_view key) = 0;
    // Deletes one key that holds no values and no subkeys, past its ACL (SeRestorePrivilege).
    // ERROR_DIR_NOT_EMPTY when it holds anything, ERROR_FILE_NOT_FOUND when it is missing,
    // ERROR_REPARSE_POINT_ENCOUNTERED when it is a link.
    virtual bool deleteEmptyKeyAsRestore(std::wstring_view key) = 0;
};

// The real registry under root (HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER, ...). OpenMic is x64
// only, so this is the native view without a KEY_WOW64_* flag.
// Access rights:
// - get(), valueNames(), subkeys(): KEY_READ.
// - set() and del(): exactly KEY_SET_VALUE | KEY_QUERY_VALUE, because on an endpoint's
//   FxProperties key administrators hold only those rights and a wider request is denied
//   (spike/FINDINGS.md).
// - createKey(): KEY_QUERY_VALUE on the created or opened key.
// - deleteTree(): KEY_QUERY_VALUE on each key on the path (to check it is not a link), and
//   DELETE | KEY_ENUMERATE_SUB_KEYS | KEY_QUERY_VALUE on the key and everything below it, each
//   opened with REG_OPTION_OPEN_LINK and deleted through that handle (NtDeleteKey). It is meant
//   for OpenMic's own keys, never FxProperties.
// nullptr for a null root.
static_assert(sizeof(void*) == 8, "the registry view assumption above holds for x64 builds only");
std::unique_ptr<IRegistry> win32Registry(HKEY root);

// An empty in-memory registry with the same contract.
std::unique_ptr<IRegistry> fakeRegistry();

}  // namespace om::install
