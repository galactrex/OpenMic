#pragma once
// The OpenMic window: concept B, live. Drawn only while it is visible and not minimised, at most
// 60 frames a second; hidden, it only finishes a pending save (LiveScreen).
#include <windows.h>

namespace om::app {

// The window's class: a second launch (and the installer, before it replaces the exe) finds the
// running window by it.
inline constexpr wchar_t kWindowClass[] = L"Galactrex.OpenMic.Window";

// Runs the window until it closes. Returns the process exit code. A second launch in the same
// session brings the running window forward and returns 0. startup: started by Windows at sign-in
// (the Run value's --startup): the window starts minimised, or only in the tray when that is on.
int runWindow(HINSTANCE instance, int show, bool startup = false);

}  // namespace om::app
