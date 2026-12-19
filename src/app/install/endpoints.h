#pragma once
// Which capture endpoints exist, and whether OpenMic can go on each one.
//
// A mic's state is read from its FxProperties key,
// HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\MMDevices\Audio\Capture\{guid}\FxProperties,
// in this order (the first that applies wins):
//   1. Ours            the LFX slot (PKEY_FX_PreMixEffectClsid, ",1") or the SFX slot
//                      (PKEY_FX_StreamEffectClsid, ",5") holds either OpenMic CLSID. A half-done
//                      or half-undone install is Ours too, so uninstall finds it whatever else the
//                      key holds, and no backup ever records our own CLSID as an original.
//   2. NotSupported    the LFX or SFX slot holds something that is not a CLSID string,
//                      or the endpoint's keys cannot be read: OpenMic would have to overwrite a
//                      value it does not understand.
//   3. VendorChainable the LFX or SFX slot holds another CLSID (spec section 6: chain it).
//   4. NotSupported    a CompositeFX value or a non-legacy ("CAPX") FX value is present
//                      (spec section 10b.1). See endpoints.cpp for the exact list.
//   5. Free            otherwise.
// An empty string or GUID_NULL in a slot counts as an empty slot. OpenMic's own CLSIDs are never
// reported as a vendor filter. Ours depends on the slots being readable: a key OpenMic cannot
// read is NotSupported even if our values are in it.
#include "app/install/registry.h"

#include <optional>
#include <string>
#include <vector>

namespace om::install {

enum class MicState { Free, Ours, VendorChainable, NotSupported };

struct Mic {
    std::wstring endpointId, guid, name;
    MicState state;
    // The foreign CLSIDs found in the LFX / SFX slots, as stored (trailing NULs trimmed).
    std::optional<std::wstring> vendorLfx, vendorSfx;
    // Which slots hold one of OpenMic's CLSIDs (either one, in either slot).
    bool ourLfxSlot = false, ourSfxSlot = false;
};

// One capture endpoint as the MMDevice API reports it.
struct Endpoint {
    std::wstring endpointId;  // IMMDevice::GetId, "{0.0.1.00000000}.{guid}"
    std::wstring guid;        // PKEY_AudioEndpoint_GUID, "{guid}": the endpoint's registry key name
    std::wstring name;        // PKEY_Device_FriendlyName
};

// Root-relative path of the endpoints' registry keys, for an IRegistry rooted at HKLM.
inline constexpr wchar_t kCaptureEndpointsKey[] =
    L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\MMDevices\\Audio\\Capture";

// Classifies each endpoint from reg (rooted at HKLM) and keeps the endpoints' order.
std::vector<Mic> classifyMics(IRegistry& reg, const std::vector<Endpoint>& endpoints);

// Active capture endpoints from IMMDeviceEnumerator, classified from reg. Initialises COM on the
// calling thread when it is not yet. *status (when not null) gets S_OK, or the first failure:
// an endpoint whose id, GUID or name cannot be read is left out, and a failure before the list
// exists returns no mics.
std::vector<Mic> listMics(IRegistry& reg, HRESULT* status = nullptr);

}  // namespace om::install
