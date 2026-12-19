// DLL entry points: the class factories for the two CLSIDs and the unload check.
#include "apo/apo_object.h"

#include "common/ids.h"

#include <windows.h>

#if defined(OM_APO_TEST) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace om::apo {
namespace {

class Factory final : public IClassFactory {
public:
    explicit constexpr Factory(Role role) : role_(role) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IClassFactory)) {
            *ppv = static_cast<IClassFactory*>(this);
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    // Static objects: lifetime is the module's, tracked through LockServer instead.
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP CreateInstance(IUnknown* outer, REFIID riid, void** ppv) override {
        return ApoObject::create(role_, outer, riid, ppv);
    }
    STDMETHODIMP LockServer(BOOL lock) override {
        if (lock)
            InterlockedIncrement(&g_serverLocks);
        else
            InterlockedDecrement(&g_serverLocks);
        return S_OK;
    }

private:
    const Role role_;
};

Factory g_lfxFactory(Role::Lfx);
Factory g_sfxFactory(Role::Sfx);

}  // namespace
}  // namespace om::apo

STDAPI DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (rclsid == om::common::CLSID_OpenMicLfx) return om::apo::g_lfxFactory.QueryInterface(riid, ppv);
    if (rclsid == om::common::CLSID_OpenMicSfx) return om::apo::g_sfxFactory.QueryInterface(riid, ppv);
    return CLASS_E_CLASSNOTAVAILABLE;
}

STDAPI DllCanUnloadNow() {
    return om::apo::g_objects == 0 && om::apo::g_serverLocks == 0 ? S_OK : S_FALSE;
}

#if defined(OM_APO_TEST) && defined(_DEBUG)
// Each /MTd module has its own CRT heap, so only a hook installed inside this DLL sees the
// allocations APOProcess would make.
namespace {
volatile LONG64 g_allocations = 0;
// Per thread as well: a test that initialises COM gets RPC worker threads whose DLL_THREAD_ATTACH
// makes this DLL's CRT allocate, which says nothing about the thread that runs APOProcess.
thread_local long long t_allocations = 0;

int __cdecl countAllocation(int allocType, void*, size_t, int, long, const unsigned char*, int) {
    if (allocType == _HOOK_ALLOC || allocType == _HOOK_REALLOC) {
        InterlockedIncrement64(&g_allocations);
        ++t_allocations;
    }
    return TRUE;
}
}  // namespace

extern "C" __declspec(dllexport) long long __cdecl OmApoTestAllocCount() {
    return InterlockedCompareExchange64(&g_allocations, 0, 0);
}

// Allocations made by the calling thread only.
extern "C" __declspec(dllexport) long long __cdecl OmApoTestThreadAllocCount() { return t_allocations; }

BOOL WINAPI DllMain(HINSTANCE, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) _CrtSetAllocHook(countAllocation);
    return TRUE;
}
#endif
