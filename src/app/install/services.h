#pragma once
// Stopping and starting Windows Audio, so the installer can replace an OpenMicApo.dll that
// audiodg.exe has loaded. Behind an interface because tests must never touch the real services:
// they use a fake, and only OpenMic.exe's elevated modes get the real one.
#include <memory>
#include <string>
#include <vector>

namespace om::install {

// How long each service gets to reach Stopped or Running.
inline constexpr unsigned long kServiceTimeoutMs = 10000;

struct IServiceControl {
    virtual ~IServiceControl() = default;
    // Stops every running service that depends on AudioEndpointBuilder (audiosrv and whatever sits
    // on top of it), dependents first, then AudioEndpointBuilder itself, waiting up to
    // kServiceTimeoutMs for each to reach Stopped. stopped is cleared, then receives every service
    // this call asked to stop, in stop order, also when the call fails half way, so the caller can
    // always start again exactly what went down. False with GetLastError() on the first failure.
    virtual bool stopAudio(std::vector<std::wstring>& stopped) = 0;
    // Starts exactly the services in stopped, in reverse stop order (AudioEndpointBuilder first,
    // then audiosrv, then what sits on top), waiting up to kServiceTimeoutMs for each to reach
    // Running. Nothing that was not stopped is started. Keeps going after a failure so as much as
    // possible comes back; notStarted is cleared, then gets "<name> (error <code>)" for each service
    // that did not reach Running. False (GetLastError() set) when AudioEndpointBuilder or audiosrv
    // is among them; a dependent that will not start is reported but not fatal, audio itself is back.
    virtual bool startAudio(const std::vector<std::wstring>& stopped, std::vector<std::wstring>& notStarted) = 0;
};

// The service control manager. Needs an elevated caller to stop or start anything.
std::unique_ptr<IServiceControl> win32ServiceControl();

}  // namespace om::install
