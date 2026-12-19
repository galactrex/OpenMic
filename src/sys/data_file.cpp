#include "sys/data_file.h"

#include <windows.h>

#include <vector>

namespace om::sys {

namespace {

// The handle's final path in the \\?\ form, or empty.
std::wstring finalPath(HANDLE h) {
    std::vector<wchar_t> buf(MAX_PATH);
    for (;;) {
        const DWORD n = GetFinalPathNameByHandleW(h, buf.data(), DWORD(buf.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
        if (n == 0) return {};
        if (n < buf.size()) return std::wstring(buf.data(), n);
        if (n > 32768) return {};
        buf.resize(n + 1);
    }
}

bool startsWithNoCase(const std::wstring& s, const std::wstring& prefix) {
    return s.size() > prefix.size() &&
           CompareStringOrdinal(s.c_str(), int(prefix.size()), prefix.c_str(), int(prefix.size()), TRUE) == CSTR_EQUAL;
}

// SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS: a pipe or device behind the name learns nothing of
// the caller; FILE_FLAG_OPEN_REPARSE_POINT: a link in the last component is opened, not followed.
constexpr DWORD kOpenFlags = FILE_FLAG_OPEN_REPARSE_POINT | SECURITY_SQOS_PRESENT | SECURITY_ANONYMOUS;

}  // namespace

bool readDataFile(const std::wstring& dataDir, const std::wstring& path, size_t maxBytes, std::string& text) {
    text.clear();
    if (dataDir.empty() || path.empty()) return false;
    HANDLE dir = CreateFileW(dataDir.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                             nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | kOpenFlags, nullptr);
    if (dir == INVALID_HANDLE_VALUE) return false;
    std::wstring root = finalPath(dir);
    CloseHandle(dir);
    if (root.empty()) return false;
    if (root.back() != L'\\') root += L'\\';

    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, kOpenFlags, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION info{};
    const bool plain = GetFileType(f) == FILE_TYPE_DISK && GetFileInformationByHandle(f, &info) &&
                       !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) &&
                       startsWithNoCase(finalPath(f), root);
    bool ok = plain;
    if (ok) {
        text.assign(maxBytes + 1, '\0');
        size_t got = 0;
        while (got < text.size()) {
            DWORD n = 0;
            if (!ReadFile(f, text.data() + got, DWORD(text.size() - got), &n, nullptr)) {
                ok = false;
                break;
            }
            if (n == 0) break;
            got += n;
        }
        ok = ok && got <= maxBytes;
        text.resize(ok ? got : 0);
    }
    CloseHandle(f);
    return ok;
}

}  // namespace om::sys
