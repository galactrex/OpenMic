#include "sys/paths.h"

#include "common/ids.h"

#include <windows.h>

#include <knownfolders.h>
#include <shlobj.h>

#include <memory>

namespace om::sys {

namespace {

bool isHex(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); }

// "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}"
bool isEndpointGuid(std::wstring_view g) {
    if (g.size() != 38 || g.front() != L'{' || g.back() != L'}') return false;
    for (size_t i = 1; i < 37; ++i) {
        const bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? g[i] != L'-' : !isHex(g[i])) return false;
    }
    return true;
}

// One spelling per GUID. Kernel object names are case-sensitive and audiodg reports the GUID upper
// case while MMDevice IDs are lower case, so the upper-case form (the one the installed DLL uses)
// is canonical. Only ASCII hex letters are touched; the caller has validated the shape.
std::wstring canonicalGuid(std::wstring_view g) {
    std::wstring out(g);
    for (wchar_t& c : out)
        if (c >= L'a' && c <= L'f') c = static_cast<wchar_t>(c - L'a' + L'A');
    return out;
}

std::wstring micPath(std::wstring_view dir, std::wstring_view endpointGuid, const wchar_t* ext) {
    if (dir.empty() || !isEndpointGuid(endpointGuid)) return {};
    return std::wstring(dir) + L"\\" + common::kMicsSubdir + L"\\" + canonicalGuid(endpointGuid) + ext;
}

struct CoTaskMemDeleter {
    void operator()(wchar_t* p) const noexcept { CoTaskMemFree(p); }
};

}  // namespace

std::wstring dataDir() {
    PWSTR raw = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_ProgramData, KF_FLAG_DEFAULT, nullptr, &raw);
    // The buffer must be freed even when the call fails.
    const std::unique_ptr<wchar_t, CoTaskMemDeleter> path(raw);
    if (FAILED(hr) || !path || path.get()[0] == L'\0') return {};
    return std::wstring(path.get()) + L"\\" + common::kDataSubdir;
}

// dataDir() is only looked up for a GUID that can name a file.
std::wstring micFile(std::wstring_view endpointGuid) {
    return isEndpointGuid(endpointGuid) ? micFileUnder(dataDir(), endpointGuid) : std::wstring();
}

std::wstring backupFile(std::wstring_view endpointGuid) {
    return isEndpointGuid(endpointGuid) ? backupFileUnder(dataDir(), endpointGuid) : std::wstring();
}

std::wstring micFileUnder(std::wstring_view dir, std::wstring_view endpointGuid) {
    return micPath(dir, endpointGuid, common::kMicFileExt);
}

std::wstring backupFileUnder(std::wstring_view dir, std::wstring_view endpointGuid) {
    return micPath(dir, endpointGuid, common::kBackupFileExt);
}

std::wstring mappingName(std::wstring_view endpointGuid) {
    if (!isEndpointGuid(endpointGuid)) return {};
    return common::kMappingPrefix + canonicalGuid(endpointGuid);
}

}  // namespace om::sys
