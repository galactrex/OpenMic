#pragma once
// One OpenMic window per Windows session. The first instance holds a named mutex for its
// lifetime; a second launch finds the first window by its class, lets it take the foreground and
// asks it to show itself, then exits. The installer uses the same mutex to ask a running copy to
// close before it replaces OpenMic.exe (Ruling 121).
#include <windows.h>

#include <string>

namespace om::ui {

inline constexpr wchar_t kInstanceMutex[] = L"Local\\Galactrex.OpenMic.Instance";

// The message a second launch sends the first window: restore, show and come to the front.
UINT showMessage();
// The message the installer sends the running window: save and quit, even when close would only
// hide it in the tray.
UINT quitMessage();

class SingleInstance {
public:
    explicit SingleInstance(const std::wstring& mutexName);
    ~SingleInstance();
    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;
    // No other instance held the mutex (also true when the mutex could not be made at all, so a
    // broken mutex never stops OpenMic from opening).
    bool first() const { return first_; }

private:
    HANDLE mutex_ = nullptr;
    bool first_ = true;
};

// Finds the first instance's top-level window by class and posts it showMessage(). False when
// there is no such window.
bool focusFirstInstance(const wchar_t* windowClass);

// For the installer: when an instance holds the mutex, posts its window quitMessage() (it saves
// what is pending and exits) and waits up to timeoutMs for the mutex to be let go. True when
// no instance is running any more.
// onlyImage: when given, only a window whose process runs that exe is asked to quit (the
// installer needs the installed exe free; a copy running from elsewhere can stay).
bool closeRunningInstance(const wchar_t* mutexName, const wchar_t* windowClass, DWORD timeoutMs,
                          const wchar_t* onlyImage = nullptr);

}  // namespace om::ui
