#pragma once
// What the new version does around its own install (OpenMic.exe --update): who reports a problem and
// when the installed copy is opened again. The steps come from the caller, so the order is testable
// without an administrator prompt or an installed OpenMic.
#include <functional>

namespace om::update {

struct Handover {
    std::function<int()> install;             // runs the install and waits; its exit code (installer.h)
    std::function<bool()> oldWindowOpen;      // the window that asked for the update is still there
    std::function<void(int exitCode)> tell;   // shows what happened
    std::function<void()> openInstalled;
};

// Returns the install's exit code. While the old window is open it reads that code and does the
// telling; once it has closed, nobody else can, and OpenMic is opened again whichever version is there.
int handOver(const Handover&);

}  // namespace om::update
