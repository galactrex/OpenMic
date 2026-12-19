// The Start menu and desktop shortcuts (installer.h).
#include "app/install/installer.h"

#include <windows.h>

#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

namespace om::install {

using Microsoft::WRL::ComPtr;

namespace {

// COM on this thread for the call's length, whatever the caller had.
struct Com {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    ~Com() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

DWORD win32(HRESULT hr) { return HRESULT_FACILITY(hr) == FACILITY_WIN32 ? HRESULT_CODE(hr) : DWORD(hr); }

DWORD makeLink(const std::wstring& link, const std::wstring& exe, const std::wstring& dir) {
    ComPtr<IShellLinkW> sl;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl));
    if (SUCCEEDED(hr)) hr = sl->SetPath(exe.c_str());
    if (SUCCEEDED(hr)) hr = sl->SetWorkingDirectory(dir.c_str());
    if (SUCCEEDED(hr)) hr = sl->SetDescription(L"Your mic, with a voice chain in every app");
    ComPtr<IPersistFile> pf;
    if (SUCCEEDED(hr)) hr = sl.As(&pf);
    if (SUCCEEDED(hr)) hr = pf->Save(link.c_str(), TRUE);
    return SUCCEEDED(hr) ? ERROR_SUCCESS : win32(hr);
}

}  // namespace

std::wstring shortcutTarget(const std::wstring& link) {
    Com com;
    ComPtr<IShellLinkW> sl;
    ComPtr<IPersistFile> pf;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&sl))) || FAILED(sl.As(&pf)) ||
        FAILED(pf->Load(link.c_str(), STGM_READ)))
        return {};
    wchar_t path[MAX_PATH * 2] = {};
    // SLGP_RAWPATH: the path as stored, not resolved through whatever is at that place now.
    if (FAILED(sl->GetPath(path, int(std::size(path)), nullptr, SLGP_RAWPATH))) return {};
    return path;
}

DWORD createShortcuts(const InstallPaths& paths) {
    if (paths.programDir.empty()) return ERROR_PATH_NOT_FOUND;
    Com com;
    const std::wstring exe = paths.programDir + L"\\" + kExeName;
    DWORD first = ERROR_SUCCESS;
    for (const std::wstring* link : {&paths.startMenuLink, &paths.desktopLink}) {
        if (link->empty()) continue;
        const DWORD e = makeLink(*link, exe, paths.programDir);
        if (first == ERROR_SUCCESS) first = e;
    }
    return first;
}

DWORD removeShortcuts(const InstallPaths& paths) {
    if (paths.programDir.empty()) return ERROR_SUCCESS;
    const std::wstring exe = paths.programDir + L"\\" + kExeName;
    DWORD first = ERROR_SUCCESS;
    for (const std::wstring* link : {&paths.startMenuLink, &paths.desktopLink}) {
        if (link->empty() || GetFileAttributesW(link->c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        if (CompareStringOrdinal(shortcutTarget(*link).c_str(), -1, exe.c_str(), -1, TRUE) != CSTR_EQUAL) continue;
        if (!DeleteFileW(link->c_str()) && first == ERROR_SUCCESS) first = GetLastError();
    }
    return first;
}

}  // namespace om::install
