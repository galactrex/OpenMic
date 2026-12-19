#include "app/install/endpoints.h"

#include <windows.h>

// The PROPERTYKEYs below are defined (selectany) in this file, so the value names come from the
// SDK instead of retyped text.
#include <initguid.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#include <audioenginebaseapo.h>

#include <combaseapi.h>
#include <propidl.h>
#include <propsys.h>
#include <wrl/client.h>

#include "common/ids.h"

#include <cstring>
#include <cwctype>
#include <iterator>
#include <string>

namespace om::install {

namespace {

using Microsoft::WRL::ComPtr;

// Legacy FX properties (audioenginebaseapo.h): OpenMic writes ",1" and ",5" and leaves the
// others alone; MFX/EFX keep running next to ours (spec section 10b.1).
const PROPERTYKEY* const kLegacyFx[] = {
    &PKEY_FX_Association,
    &PKEY_FX_PreMixEffectClsid,
    &PKEY_FX_PostMixEffectClsid,
    &PKEY_FX_UserInterfaceClsid,
    &PKEY_FX_FriendlyName,
    &PKEY_FX_StreamEffectClsid,
    &PKEY_FX_ModeEffectClsid,
    &PKEY_FX_EndpointEffectClsid,
    &PKEY_FX_KeywordDetector_StreamEffectClsid,
    &PKEY_FX_KeywordDetector_ModeEffectClsid,
    &PKEY_FX_KeywordDetector_EndpointEffectClsid,
    &PKEY_FX_Offload_StreamEffectClsid,
    &PKEY_FX_Offload_ModeEffectClsid,
    &PKEY_SFX_ProcessingModes_Supported_For_Streaming,
    &PKEY_MFX_ProcessingModes_Supported_For_Streaming,
    &PKEY_EFX_ProcessingModes_Supported_For_Streaming,
    &PKEY_SFX_KeywordDetector_ProcessingModes_Supported_For_Streaming,
    &PKEY_MFX_KeywordDetector_ProcessingModes_Supported_For_Streaming,
    &PKEY_EFX_KeywordDetector_ProcessingModes_Supported_For_Streaming,
    &PKEY_SFX_Offload_ProcessingModes_Supported_For_Streaming,
    &PKEY_MFX_Offload_ProcessingModes_Supported_For_Streaming,
};

// Every other property in the two FX families blocks the mic. Spec section 10b.1 names the
// composite keys (",13" to ",15"; the SDK's PKEY_CompositeFX_* run to ",20") and "CAPX" without
// defining CAPX, so the reading is conservative: PKEY_FX_SupportAppLauncher (",21") to
// PKEY_FX_OEM_Preferred_EffectPack_Id (",36"), PKEY_APO_SWFallback_ProcessingModes, any property
// ID the SDK does not define, and malformed names in these families all count. Revisit after the
// Task 26 research. Vendor-private properties (other format IDs) are not FX properties: the
// audio engine does not load effects from them, and real Realtek keys are full of them.
const GUID& fxFmtid() { return PKEY_FX_Association.fmtid; }
const GUID& modesFmtid() { return PKEY_SFX_ProcessingModes_Supported_For_Streaming.fmtid; }

bool isHex(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); }

// "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}"
bool isBracedGuid(std::wstring_view g) {
    if (g.size() != 38 || g.front() != L'{' || g.back() != L'}') return false;
    for (size_t i = 1; i < 37; ++i) {
        const bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? g[i] != L'-' : !isHex(g[i])) return false;
    }
    return true;
}

std::wstring braced(const GUID& g) {
    wchar_t buf[39] = {};
    return StringFromGUID2(g, buf, static_cast<int>(std::size(buf))) == 39 ? std::wstring(buf) : std::wstring();
}

// Braced GUID text compares case-insensitively; only ASCII hex is involved.
bool sameGuidText(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (towupper(a[i]) != towupper(b[i])) return false;
    return true;
}

std::wstring keyName(const PROPERTYKEY& k) { return braced(k.fmtid) + L"," + std::to_wstring(k.pid); }

// True when the value name puts the mic outside the legacy model OpenMic supports.
bool blocksMic(std::wstring_view name) {
    if (name.size() < 39 || name[38] != L',') return false;
    const std::wstring_view fmtid = name.substr(0, 38);
    const bool fx = sameGuidText(fmtid, braced(fxFmtid()));
    if (!fx && !sameGuidText(fmtid, braced(modesFmtid()))) return false;
    // Canonical decimal only ("1", not "01", "+1" or "1 "); anything else is an unknown property.
    const std::wstring_view digits = name.substr(39);
    if (digits.empty() || digits.size() > 10 || (digits.size() > 1 && digits[0] == L'0')) return true;
    unsigned long long pid = 0;
    for (wchar_t c : digits) {
        if (c < L'0' || c > L'9') return true;
        pid = pid * 10 + static_cast<unsigned>(c - L'0');
    }
    if (pid > MAXDWORD) return true;
    for (const PROPERTYKEY* k : kLegacyFx)
        if (k->pid == pid && IsEqualGUID(k->fmtid, fx ? fxFmtid() : modesFmtid())) return false;
    return true;
}

struct Slot {
    enum Kind { Empty, Clsid, Garbage, Unreadable } kind;
    std::wstring clsid;
};

Slot readSlot(IRegistry& reg, const std::wstring& fxKey, const PROPERTYKEY& key) {
    const auto v = reg.get(fxKey, keyName(key));
    if (!v) return {GetLastError() == ERROR_FILE_NOT_FOUND ? Slot::Empty : Slot::Unreadable, {}};
    // These slots hold REG_SZ CLSIDs (spike/FINDINGS.md); any other type is a value OpenMic does
    // not understand and must not overwrite.
    if (v->type != REG_SZ || v->data.size() % sizeof(wchar_t) != 0) return {Slot::Garbage, {}};
    std::wstring s(v->data.size() / sizeof(wchar_t), L'\0');
    if (!s.empty()) std::memcpy(s.data(), v->data.data(), v->data.size());
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    if (s.empty()) return {Slot::Empty, {}};
    if (!isBracedGuid(s)) return {Slot::Garbage, {}};
    if (sameGuidText(s, braced(GUID{}))) return {Slot::Empty, {}};
    return {Slot::Clsid, s};
}

bool isOurClsid(const std::wstring& s) {
    return sameGuidText(s, braced(common::CLSID_OpenMicLfx)) || sameGuidText(s, braced(common::CLSID_OpenMicSfx));
}

Mic classify(IRegistry& reg, const Endpoint& ep) {
    Mic m{ep.endpointId, ep.guid, ep.name, MicState::NotSupported, {}, {}};
    // The GUID becomes a registry path; anything but a braced GUID could name another key.
    if (!isBracedGuid(ep.guid)) return m;
    const std::wstring epKey = std::wstring(kCaptureEndpointsKey) + L"\\" + ep.guid;
    // A missing endpoint key means the registry and the device list disagree; installing would
    // then create keys for a device Windows does not have.
    reg.subkeys(epKey);
    if (GetLastError() != ERROR_SUCCESS) return m;

    const std::wstring fxKey = epKey + L"\\FxProperties";
    const std::vector<std::wstring> names = reg.valueNames(fxKey);
    const DWORD listed = GetLastError();
    if (listed == ERROR_FILE_NOT_FOUND) {
        m.state = MicState::Free;
        return m;
    }
    if (listed != ERROR_SUCCESS) return m;

    const Slot lfx = readSlot(reg, fxKey, PKEY_FX_PreMixEffectClsid);
    const Slot sfx = readSlot(reg, fxKey, PKEY_FX_StreamEffectClsid);
    m.ourLfxSlot = lfx.kind == Slot::Clsid && isOurClsid(lfx.clsid);
    m.ourSfxSlot = sfx.kind == Slot::Clsid && isOurClsid(sfx.clsid);
    if (lfx.kind == Slot::Clsid && !m.ourLfxSlot) m.vendorLfx = lfx.clsid;
    if (sfx.kind == Slot::Clsid && !m.ourSfxSlot) m.vendorSfx = sfx.clsid;

    if (m.ourLfxSlot || m.ourSfxSlot) {
        m.state = MicState::Ours;
        return m;
    }
    const auto blocked = [](const Slot& s) { return s.kind == Slot::Garbage || s.kind == Slot::Unreadable; };
    if (blocked(lfx) || blocked(sfx)) return m;
    if (m.vendorLfx || m.vendorSfx) {
        m.state = MicState::VendorChainable;
        return m;
    }
    for (const std::wstring& name : names)
        if (blocksMic(name)) return m;
    m.state = MicState::Free;
    return m;
}

HRESULT readString(IPropertyStore* store, const PROPERTYKEY& key, std::wstring& out) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    HRESULT hr = store->GetValue(key, &pv);
    if (SUCCEEDED(hr)) {
        if (pv.vt == VT_LPWSTR && pv.pwszVal && pv.pwszVal[0] != L'\0')
            out = pv.pwszVal;
        else
            hr = HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    }
    PropVariantClear(&pv);
    return hr;
}

// Reads one endpoint; any failure leaves it out of the list.
HRESULT readEndpoint(IMMDevice* device, Endpoint& ep) {
    LPWSTR id = nullptr;
    HRESULT hr = device->GetId(&id);
    if (SUCCEEDED(hr)) ep.endpointId = id ? id : L"";
    CoTaskMemFree(id);
    if (FAILED(hr)) return hr;
    if (ep.endpointId.empty()) return HRESULT_FROM_WIN32(ERROR_INVALID_DATA);
    ComPtr<IPropertyStore> store;
    hr = device->OpenPropertyStore(STGM_READ, store.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return hr;
    hr = readString(store.Get(), PKEY_AudioEndpoint_GUID, ep.guid);
    if (FAILED(hr)) return hr;
    return readString(store.Get(), PKEY_Device_FriendlyName, ep.name);
}

// COM must already be initialised on this thread.
HRESULT activeCaptureEndpoints(std::vector<Endpoint>& out) {
    ComPtr<IMMDeviceEnumerator> enumerator;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(enumerator.ReleaseAndGetAddressOf()));
    if (FAILED(hr)) return hr;
    ComPtr<IMMDeviceCollection> devices;
    hr = enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, devices.ReleaseAndGetAddressOf());
    if (FAILED(hr)) return hr;
    UINT count = 0;
    hr = devices->GetCount(&count);
    if (FAILED(hr)) return hr;
    HRESULT first = S_OK;
    for (UINT i = 0; i < count; ++i) {
        ComPtr<IMMDevice> device;
        Endpoint ep;
        hr = devices->Item(i, device.ReleaseAndGetAddressOf());
        if (SUCCEEDED(hr)) hr = readEndpoint(device.Get(), ep);
        if (SUCCEEDED(hr))
            out.push_back(std::move(ep));
        else if (SUCCEEDED(first))
            first = hr;
    }
    return first;
}

}  // namespace

std::vector<Mic> classifyMics(IRegistry& reg, const std::vector<Endpoint>& endpoints) {
    std::vector<Mic> mics;
    mics.reserve(endpoints.size());
    for (const Endpoint& ep : endpoints) mics.push_back(classify(reg, ep));
    return mics;
}

std::vector<Mic> listMics(IRegistry& reg, HRESULT* status) {
    // RPC_E_CHANGED_MODE: the thread already runs COM in another apartment, which serves just
    // as well; only a successful call here is balanced with CoUninitialize.
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) {
        if (status) *status = init;
        return {};
    }
    std::vector<Endpoint> endpoints;
    const HRESULT hr = activeCaptureEndpoints(endpoints);
    if (SUCCEEDED(init)) CoUninitialize();
    if (status) *status = hr;
    return classifyMics(reg, endpoints);
}

}  // namespace om::install
