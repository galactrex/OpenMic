#include "app/install/services.h"

#include <windows.h>

#include <cstdint>
#include <optional>
#include <utility>

namespace om::install {

namespace {

constexpr wchar_t kEndpointBuilder[] = L"AudioEndpointBuilder";
constexpr wchar_t kAudioSrv[] = L"audiosrv";
constexpr DWORD kPollMs = 100;

class ScHandle {
public:
    explicit ScHandle(SC_HANDLE h = nullptr) : h_(h) {}
    ~ScHandle() {
        if (h_) CloseServiceHandle(h_);
    }
    ScHandle(const ScHandle&) = delete;
    ScHandle& operator=(const ScHandle&) = delete;
    SC_HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ != nullptr; }

private:
    SC_HANDLE h_;
};

bool sameName(const std::wstring& a, const std::wstring& b) {
    return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::optional<DWORD> currentState(SC_HANDLE svc) {
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    if (!QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed))
        return std::nullopt;
    return ssp.dwCurrentState;
}

// Polls until the service reaches want. ERROR_SERVICE_REQUEST_TIMEOUT when it does not within
// kServiceTimeoutMs.
DWORD waitFor(SC_HANDLE svc, DWORD want) {
    const ULONGLONG deadline = GetTickCount64() + kServiceTimeoutMs;
    for (;;) {
        const std::optional<DWORD> st = currentState(svc);
        if (!st) return GetLastError();
        if (*st == want) return ERROR_SUCCESS;
        // A service that fell back to Stopped while starting has failed; waiting longer is pointless.
        if (want == SERVICE_RUNNING && *st == SERVICE_STOPPED) return ERROR_SERVICE_NOT_ACTIVE;
        if (GetTickCount64() >= deadline) return ERROR_SERVICE_REQUEST_TIMEOUT;
        Sleep(kPollMs);
    }
}

// The running services that depend on name, directly or not, in the order to stop them
// (EnumDependentServices lists them in reverse start order).
DWORD activeDependents(SC_HANDLE scm, const wchar_t* name, std::vector<std::wstring>& out) {
    out.clear();
    const ScHandle svc(OpenServiceW(scm, name, SERVICE_ENUMERATE_DEPENDENTS));
    if (!svc) return GetLastError();
    DWORD needed = 0, count = 0;
    if (EnumDependentServicesW(svc.get(), SERVICE_ACTIVE, nullptr, 0, &needed, &count)) return ERROR_SUCCESS;
    if (GetLastError() != ERROR_MORE_DATA) return GetLastError();
    // The list can grow between the two calls; retry with the new size.
    for (int attempt = 0; attempt < 4; ++attempt) {
        std::vector<uint8_t> buf(needed);
        auto* list = reinterpret_cast<ENUM_SERVICE_STATUSW*>(buf.data());
        if (EnumDependentServicesW(svc.get(), SERVICE_ACTIVE, list, needed, &needed, &count)) {
            for (DWORD i = 0; i < count; ++i) out.emplace_back(list[i].lpServiceName);
            return ERROR_SUCCESS;
        }
        if (GetLastError() != ERROR_MORE_DATA) return GetLastError();
    }
    return ERROR_MORE_DATA;
}

DWORD stopOne(SC_HANDLE scm, const std::wstring& name) {
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_STOP | SERVICE_QUERY_STATUS));
    if (!svc) return GetLastError();
    const std::optional<DWORD> st = currentState(svc.get());
    if (!st) return GetLastError();
    if (*st == SERVICE_STOPPED) return ERROR_SUCCESS;
    if (*st != SERVICE_STOP_PENDING) {
        SERVICE_STATUS status{};
        if (!ControlService(svc.get(), SERVICE_CONTROL_STOP, &status) && GetLastError() != ERROR_SERVICE_NOT_ACTIVE)
            return GetLastError();
    }
    return waitFor(svc.get(), SERVICE_STOPPED);
}

DWORD startOne(SC_HANDLE scm, const std::wstring& name) {
    const ScHandle svc(OpenServiceW(scm, name.c_str(), SERVICE_START | SERVICE_QUERY_STATUS));
    if (!svc) return GetLastError();
    // A service still stopping refuses to start; let it finish first.
    const std::optional<DWORD> st = currentState(svc.get());
    if (!st) return GetLastError();
    if (*st == SERVICE_RUNNING) return ERROR_SUCCESS;
    if (*st == SERVICE_STOP_PENDING) {
        const DWORD e = waitFor(svc.get(), SERVICE_STOPPED);
        if (e != ERROR_SUCCESS) return e;
    }
    if (*st != SERVICE_START_PENDING && !StartServiceW(svc.get(), 0, nullptr) &&
        GetLastError() != ERROR_SERVICE_ALREADY_RUNNING)
        return GetLastError();
    return waitFor(svc.get(), SERVICE_RUNNING);
}

// The work of stopAudio and startAudio, returning the error code instead of setting it: the
// ScHandle destructors call CloseServiceHandle, which may change GetLastError(), so the caller
// sets it only after every handle is closed.
DWORD stopAll(std::vector<std::wstring>& stopped) {
    stopped.clear();
    const ScHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!scm) return GetLastError();
    std::vector<std::wstring> order;
    DWORD e = activeDependents(scm.get(), kEndpointBuilder, order);
    if (e != ERROR_SUCCESS) return e;
    order.emplace_back(kEndpointBuilder);
    for (const std::wstring& name : order) {
        // Recorded before the stop: one that times out half way still needs starting again.
        stopped.push_back(name);
        e = stopOne(scm.get(), name);
        if (e != ERROR_SUCCESS) return e;
    }
    return ERROR_SUCCESS;
}

DWORD startAll(const std::vector<std::wstring>& stopped, std::vector<std::wstring>& notStarted) {
    notStarted.clear();
    if (stopped.empty()) return ERROR_SUCCESS;
    const ScHandle scm(OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT));
    if (!scm) {
        const DWORD e = GetLastError();
        for (const std::wstring& name : stopped) notStarted.push_back(name + L" (error " + std::to_wstring(e) + L")");
        return e;
    }
    DWORD critical = ERROR_SUCCESS;
    for (auto it = stopped.rbegin(); it != stopped.rend(); ++it) {
        const DWORD e = startOne(scm.get(), *it);
        if (e == ERROR_SUCCESS) continue;
        notStarted.push_back(*it + L" (error " + std::to_wstring(e) + L")");
        const bool audio = sameName(*it, kEndpointBuilder) || sameName(*it, kAudioSrv);
        if (audio && critical == ERROR_SUCCESS) critical = e;
    }
    return critical;
}

class Win32ServiceControl final : public IServiceControl {
public:
    bool stopAudio(std::vector<std::wstring>& stopped) override {
        const DWORD e = stopAll(stopped);
        SetLastError(e);
        return e == ERROR_SUCCESS;
    }

    bool startAudio(const std::vector<std::wstring>& stopped, std::vector<std::wstring>& notStarted) override {
        const DWORD e = startAll(stopped, notStarted);
        SetLastError(e);
        return e == ERROR_SUCCESS;
    }
};

}  // namespace

std::unique_ptr<IServiceControl> win32ServiceControl() { return std::make_unique<Win32ServiceControl>(); }

}  // namespace om::install
