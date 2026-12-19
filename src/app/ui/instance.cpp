#include "app/ui/instance.h"

#include <iterator>

namespace om::ui {

UINT showMessage() {
    static const UINT msg = RegisterWindowMessageW(L"Galactrex.OpenMic.Show");
    return msg;
}

UINT quitMessage() {
    static const UINT msg = RegisterWindowMessageW(L"Galactrex.OpenMic.Quit");
    return msg;
}

SingleInstance::SingleInstance(const std::wstring& mutexName) {
    // Owned for the instance's lifetime, so the installer can wait on it (closeRunningInstance).
    mutex_ = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    const DWORD e = GetLastError();
    if (mutex_ && e == ERROR_ALREADY_EXISTS) {
        first_ = false;
        CloseHandle(mutex_);
        mutex_ = nullptr;
    } else if (!mutex_ && e == ERROR_ACCESS_DENIED) {
        // Made by another account's elevated copy in this session: still a running instance.
        first_ = false;
    }
}

SingleInstance::~SingleInstance() {
    if (mutex_) {
        ReleaseMutex(mutex_);
        CloseHandle(mutex_);
    }
}

bool focusFirstInstance(const wchar_t* windowClass) {
    const HWND w = FindWindowW(windowClass, nullptr);
    if (!w) return false;
    // This process was just started by the person, so it may hand the foreground on.
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid) AllowSetForegroundWindow(pid);
    return PostMessageW(w, showMessage(), 0, 0) != FALSE;
}

namespace {
// The exe of the process that owns w, or empty.
std::wstring imageOf(HWND w) {
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    const HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    if (!p) return {};
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = DWORD(std::size(buf));
    const bool ok = QueryFullProcessImageNameW(p, 0, buf, &n) != FALSE;
    CloseHandle(p);
    return ok ? std::wstring(buf, n) : std::wstring();
}
}  // namespace

bool closeRunningInstance(const wchar_t* mutexName, const wchar_t* windowClass, DWORD timeoutMs, const wchar_t* onlyImage) {
    const HWND w = FindWindowW(windowClass, nullptr);
    if (onlyImage && *onlyImage && w) {
        const std::wstring image = imageOf(w);
        if (!image.empty() && CompareStringOrdinal(image.c_str(), -1, onlyImage, -1, TRUE) != CSTR_EQUAL) return true;
    }
    const HANDLE m = OpenMutexW(SYNCHRONIZE, FALSE, mutexName);
    if (!m) return GetLastError() == ERROR_FILE_NOT_FOUND;  // nothing running; access denied = unknown
    if (w) PostMessageW(w, quitMessage(), 0, 0);
    const DWORD r = WaitForSingleObject(m, timeoutMs);
    const bool gone = r == WAIT_OBJECT_0 || r == WAIT_ABANDONED;
    if (gone) ReleaseMutex(m);
    CloseHandle(m);
    return gone;
}

}  // namespace om::ui
