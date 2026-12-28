#include "window.h"

#include "app/install/endpoints.h"
#include "app/install/installer.h"
#include "app/install/registry.h"
#include "app/update/key.h"
#include "app/update/updater.h"
#include "embedded.h"
#include "resource.h"
#include "app/ui/autoflow.h"
#include "app/ui/autoscreen.h"
#include "app/sound/sound.h"
#include "app/ui/draw_util.h"
#include "app/ui/flow.h"
#include "app/ui/gfx.h"
#include "app/ui/hold.h"
#include "app/ui/input.h"
#include "app/ui/instance.h"
#include "app/ui/layout.h"
#include "app/ui/live.h"
#include "app/ui/overlay.h"
#include "app/ui/still.h"
#include "app/ui/strings.h"
#include "app/ui/titlebar.h"
#include "app/ui/tokens.h"
#include "app/ui/uia.h"
#include "app/ui/voiceprint.h"
#include "sys/paths.h"

#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <cstring>
#include <ctime>
#include <future>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace om::app {

namespace {

using namespace om::ui;

constexpr const wchar_t* kClassName = kWindowClass;
constexpr double kFrameSec = 1.0 / 60.0;
constexpr double kCaretBlinkSec = 0.53;  // Windows' default caret blink half-period
// The tray icon's callback message and id.
constexpr UINT kTrayMessage = WM_APP + 1;
constexpr UINT kTrayId = 1;
// The tray and update preferences: a few lines in the data folder, removed with it on uninstall.
constexpr wchar_t kPrefsFile[] = L"\\app.txt";
// The first look for an update waits until the window has settled; after that the clock is read once
// an hour, which also spaces out new tries after a failed one.
constexpr double kFirstCheckSec = 10.0, kCheckEverySec = 3600.0;
constexpr DWORD kHiddenWaitMs = 500;
constexpr float kMinWidthDip = 1100.f, kMinHeightDip = 700.f;
constexpr float kStartWidthDip = 1440.f, kStartHeightDip = 900.f;

double nowSec() {
    static const double freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return double(f.QuadPart);
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return double(c.QuadPart) / freq;
}

TopHot topHot(const Hit& h) {
    switch (h.target) {
    case Target::Mic: return TopHot::Mic;
    case Target::Voice: return TopHot::Voice;
    case Target::Auto: return TopHot::Auto;
    case Target::AbA: return TopHot::A;
    case Target::AbB: return TopHot::B;
    case Target::Power: return TopHot::Power;
    default: return TopHot::None;
    }
}

std::wstring modulePath() {
    std::wstring path(MAX_PATH, L'\0');
    for (;;) {
        const DWORD n = GetModuleFileNameW(nullptr, path.data(), DWORD(path.size()));
        if (n == 0) return {};
        if (n < path.size()) return path.substr(0, n);
        if (path.size() >= 32768) return {};
        path.resize(path.size() * 2);
    }
}

bool fileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

MicKind kindOf(install::MicState s) {
    switch (s) {
    case install::MicState::Ours: return MicKind::Ours;
    case install::MicState::NotSupported: return MicKind::NotSupported;
    default: return MicKind::Free;  // Free, and a vendor filter OpenMic chains
    }
}

MicRow rowOf(const install::Mic& m) { return {m.guid, m.name, kindOf(m.state)}; }

// This running program's own version (strings.h).
update::Version ownVersion() {
    update::Version v;
    std::string text;
    for (const wchar_t c : std::wstring_view(str::kVersion)) text.push_back(char(c));  // digits and dots
    update::parseVersion(text, v);
    return v;
}

class Window;

// What the flow asks of the system, for this window.
class Host : public FlowHost {
public:
    explicit Host(Window& w) : w_(w) {}
    bool startElevated(const std::wstring& args, bool& cancelled) override;
    std::vector<MicRow> listMics() override;
    void selectMic(const MicRow&) override;
    void clearChainFailed() override;
    bool canStartWithWindows() override;
    bool isInstalled() override;
    bool startsWithWindows() override;
    bool setStartWithWindows(bool on) override;
    bool trayOn() override;
    void setTray(bool on) override;
    bool startUninstall() override;
    void quit() override;
    bool canUpdate() override;
    bool updatesOn() override;
    void setUpdates(bool on) override;
    void startUpdate() override;

private:
    Window& w_;
};

// What Auto asks of the system: the selected mic, a thread to think on, and the speakers.
class Sounds : public AutoHost {
public:
    explicit Sounds(Window& w) : w_(w) {}
    void openMic() override;
    void closeMic() override;
    bool readMic(std::vector<float>& out, double& fs, int& channels) override { return mic_.read(out, fs, channels); }
    bool micIsRaw() override;
    void work(std::vector<float> mono, double fs, dsp::ChainParams style) override {
        thinking_ = std::async(std::launch::async,
                               [mono = std::move(mono), fs, style] { return tune::makeTake(mono, fs, style); });
    }
    std::optional<tune::Take> worked() override {
        if (!thinking_.valid() || thinking_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return {};
        return thinking_.get();
    }
    void play(std::shared_ptr<const std::vector<float>> clip, double fs, size_t from) override {
        player_.play(std::move(clip), fs, from);
    }
    void stopPlaying() override { player_.stop(); }
    long long playedTo() override { return player_.position(); }
    void askVoiceName() override;

private:
    Window& w_;
    sound::Recorder mic_;
    sound::Player player_;
    std::future<tune::Take> thinking_;
};

// The window's own recording of the selected mic (hold.h), so the filter runs without a call open.
class Holder : public HoldHost {
public:
    void open(const std::wstring& guid) override { mic_.start(guid, false); }
    void close() override { mic_.stop(); }
    bool failed() override { return mic_.failed(); }

private:
    sound::Recorder mic_;
};

// Accessible item ids (uia.h): stable for as long as an item is shown.
namespace acc {
constexpr int kMic = 1, kVoice = 2, kCompare = 3, kPower = 4, kMore = 5, kUpdate = 6, kAuto = 7, kBand = 10, kStage = 20,
              kVoiceRow = 100, kFlowRow = 200, kTitle = 300, kBody = 301, kField = 320, kPrimary = 321, kSecondary = 322,
              kAutoText = 400, kAutoButton = 410;
}

class Window : public AccSource {
public:
    Window() : live_(sys::dataDir()), input_(live_.model()), host_(*this), flow_(host_, live_.model()), sounds_(*this),
          auto_(sounds_, live_.model()) {}
    ~Window();

    bool create(HINSTANCE instance, int show, bool startup);

    std::vector<AccItem> accItems() override;
    void accInvoke(int id) override;
    void accToggle(int id) override;
    void accSetRange(int id, double value) override;
    void accSetText(int id, const std::wstring& text) override;
    void loop();
    LRESULT handle(UINT msg, WPARAM wParam, LPARAM lParam);
    // Set from WM_NCCREATE, before CreateWindowExW returns: messages arrive from then on.
    void attach(HWND hwnd) { hwnd_ = hwnd; }

private:
    friend class Host;
    friend class Sounds;
    float scale() const { return float(GetDpiForWindow(hwnd_)) / 96.f; }
    bool visible() const { return IsWindowVisible(hwnd_) && !IsIconic(hwnd_); }
    void pickStartMic();
    void offerReapply();
    void resize();
    void pollElevated();
    void pollUpdate();
    void endUpdate(UpdateEnd, int exitCode = 0);
    void setTray(bool on);
    void loadPrefs();
    void savePrefs() const;
    void showFromOutside(bool openAppMenu);
    void trayMenu();
    bool overMore(Point p) const {
        const RectF m = titleBarLayout(layout_.width).more;
        return m.left >= kS7 && m.contains(p.x, p.y);
    }
    bool overUpdate(Point p) const {
        return updateShown() && titleBarLayout(layout_.width, true).update.contains(p.x, p.y);
    }
    // Auto has the window to itself: an update would close it under the person's reading.
    bool updateShown() const { return flow_.updateReady() && !auto_.open(); }
    void frame(bool visible);
    void tellFocus();
    void accAuto(std::vector<AccItem>&) const;
    void render();
    void drawFocus();
    void onAction(Action action);
    Point dip(LPARAM lParam) const {
        const float s = scale();
        return {GET_X_LPARAM(lParam) / s, GET_Y_LPARAM(lParam) / s};
    }

    HWND hwnd_ = nullptr;
    Gfx gfx_;
    TitleBar rail_;
    LiveScreen live_;
    Input input_;
    VoiceprintCache cache_;
    Layout layout_;
    ScreenState screen_;
    Cursor cursor_ = Cursor::Arrow;
    bool trackingLeave_ = false;
    int wheelRest_ = 0;
    double lastFrame_ = -1.0;

    Host host_;
    Flow flow_;
    Sounds sounds_;
    AutoFlow auto_;
    Holder holder_;  // outlives hold_, which closes it
    MicHold hold_{holder_};
    bool autoSoon_ = false;  // Auto's recording is about to make the filter start
    HANDLE elevated_ = nullptr;  // the running --elevated add-mic / remove-mic
    bool tray_ = false, trayShown_ = false;
    bool moreHot_ = false, updateHot_ = false;
    bool canUpdate_ = false;
    update::Prefs updates_;
    update::Worker updater_{update::fetchFromGitHub};
    double nextCheck_ = 0.0;
    update::Release release_;       // the newer version on offer
    update::StagedExe staged_;      // its exe, held while installer_ runs
    HANDLE installer_ = nullptr;    // OpenMic.exe --update of the new version; it closes this window
    bool quitting_ = false;
    bool closeWhenDone_ = false;  // closed while an add or remove ran: end once it has finished
    UINT taskbarCreated_ = 0;
    std::unique_ptr<Uia> uia_;
    int accFocus_ = 0;  // the item Narrator was last told has the focus
    int focusedId();
};

bool Host::startElevated(const std::wstring& args, bool& cancelled) {
    cancelled = false;
    const std::wstring self = modulePath();
    SHELLEXECUTEINFOW sei{sizeof sei};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.hwnd = w_.hwnd_;
    sei.lpVerb = L"runas";
    sei.lpFile = self.c_str();
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    if (self.empty() || !ShellExecuteExW(&sei)) {
        cancelled = GetLastError() == ERROR_CANCELLED;
        return false;
    }
    if (!sei.hProcess) {
        SetLastError(ERROR_INVALID_HANDLE);
        return false;
    }
    w_.elevated_ = sei.hProcess;
    return true;
}

std::vector<MicRow> Host::listMics() {
    const std::unique_ptr<install::IRegistry> hklm = install::win32Registry(HKEY_LOCAL_MACHINE);
    std::vector<MicRow> rows;
    for (const install::Mic& m : install::listMics(*hklm)) rows.push_back(rowOf(m));
    return rows;
}

void Host::selectMic(const MicRow& m) { w_.live_.selectMic(m.guid, m.name); }
void Host::clearChainFailed() { w_.live_.link().clearChainFailed(); }

void Sounds::openMic() {
    w_.autoSoon_ = true;
    mic_.start(w_.live_.model().mic());
}
void Sounds::closeMic() {
    mic_.stop();
    w_.autoSoon_ = false;
}
// The switch to B went into the block when it opened; a filter that runs reads it within 10 ms.
bool Sounds::micIsRaw() { return w_.live_.hearing(); }
void Sounds::askVoiceName() { w_.flow_.askVoiceName(); }

bool Host::canStartWithWindows() {
    const install::InstallPaths p = install::realInstallPaths({}, {});
    return !p.programDir.empty() && fileExists(p.programDir + L"\\" + install::kExeName);
}

bool Host::isInstalled() {
    const install::InstallPaths p = install::realInstallPaths({}, {});
    const DWORD data = p.dataDir.empty() ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(p.dataDir.c_str());
    return canStartWithWindows() && data != INVALID_FILE_ATTRIBUTES && (data & FILE_ATTRIBUTE_DIRECTORY);
}

bool Host::startsWithWindows() {
    const std::unique_ptr<install::IRegistry> hkcu = install::win32Registry(HKEY_CURRENT_USER);
    return install::startsWithWindows(*hkcu, install::realInstallPaths({}, {}));
}

bool Host::setStartWithWindows(bool on) {
    const std::unique_ptr<install::IRegistry> hkcu = install::win32Registry(HKEY_CURRENT_USER);
    const DWORD e = install::setStartWithWindows(*hkcu, install::realInstallPaths({}, {}), on);
    SetLastError(e);
    return e == ERROR_SUCCESS;
}

bool Host::canUpdate() { return w_.canUpdate_; }
bool Host::updatesOn() { return w_.updates_.on; }

void Host::setUpdates(bool on) {
    w_.updates_.on = on;
    w_.savePrefs();
    w_.nextCheck_ = nowSec();
}

void Host::startUpdate() { w_.updater_.download(w_.release_, update::stagingDir()); }

bool Host::trayOn() { return w_.tray_; }

void Host::setTray(bool on) {
    w_.setTray(on);
    w_.savePrefs();
}

bool Host::startUninstall() {
    // The installed exe, as Apps & Features runs it; a copy that was never installed has nothing
    // of its own to remove, so it runs itself and reports that.
    const install::InstallPaths p = install::realInstallPaths({}, {});
    std::wstring exe = p.programDir.empty() ? L"" : p.programDir + L"\\" + install::kExeName;
    if (exe.empty() || !fileExists(exe)) exe = modulePath();
    SHELLEXECUTEINFOW sei{sizeof sei};
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.hwnd = w_.hwnd_;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.lpParameters = L"--uninstall";
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) return false;
    update::clearStaging(update::stagingDir());
    // This process must not hold the program folder while it is removed.
    quit();
    return true;
}

void Host::quit() {
    w_.quitting_ = true;
    PostMessageW(w_.hwnd_, WM_CLOSE, 0, 0);
}

Window::~Window() {
    if (elevated_) CloseHandle(elevated_);
    if (installer_) CloseHandle(installer_);
}

Window* fromHwnd(HWND hwnd) { return reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)); }

LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(cs->lpCreateParams));
        static_cast<Window*>(cs->lpCreateParams)->attach(hwnd);
    }
    Window* w = fromHwnd(hwnd);
    return w ? w->handle(msg, wParam, lParam) : DefWindowProcW(hwnd, msg, wParam, lParam);
}

bool Window::create(HINSTANCE instance, int show, bool startup) {
    WNDCLASSEXW wc{sizeof wc};
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = wndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // Both sizes at this monitor's metrics, so the taskbar and the Alt+Tab list get a drawn size, not a scaled one.
    wc.hIcon = HICON(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                                GetSystemMetrics(SM_CYICON), 0));
    wc.hIconSm = HICON(LoadImageW(instance, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                  GetSystemMetrics(SM_CYSMICON), 0));
    wc.lpszClassName = kClassName;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    // Start at the concept's 1440 x 900, no larger than 90 % of the work area, centred on it.
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const float s = float(GetDpiForSystem()) / 96.f;
    const int ww = std::min(int(kStartWidthDip * s), int((work.right - work.left) * 0.9));
    const int wh = std::min(int(kStartHeightDip * s), int((work.bottom - work.top) * 0.9));
    hwnd_ = CreateWindowExW(0, kClassName, L"OpenMic", WS_OVERLAPPEDWINDOW, work.left + (work.right - work.left - ww) / 2,
                            work.top + (work.bottom - work.top - wh) / 2, ww, wh, nullptr, nullptr, instance, this);
    if (!hwnd_) return false;
    TitleBar::prepareWindow(hwnd_);
    rail_.attach(&gfx_);
    if (!gfx_.init(hwnd_)) {
        // No Direct3D or Direct2D device at all: nothing can be drawn.
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
        return false;
    }
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    uia_ = std::make_unique<Uia>(hwnd_, *this);
    loadPrefs();
    // Only the installed exe updates itself: a copy running from elsewhere would replace a program it is not.
    const install::InstallPaths paths = install::realInstallPaths({}, {});
    canUpdate_ = update::hasKey(update::kUpdateKey) && !paths.programDir.empty() &&
                 CompareStringOrdinal(modulePath().c_str(), -1, (paths.programDir + L"\\" + install::kExeName).c_str(), -1,
                                      TRUE) == CSTR_EQUAL;
    nextCheck_ = nowSec() + kFirstCheckSec;
    if (tray_) setTray(true);
    pickStartMic();
    resize();
    // At sign-in the window waits out of the way: in the tray when it is on, else minimised.
    if (!(startup && tray_)) {
        ShowWindow(hwnd_, startup ? SW_SHOWMINNOACTIVE : show);
        UpdateWindow(hwnd_);
    }
    offerReapply();
    return true;
}

// A driver or Windows update can rewrite a mic's filter slots; offer to put OpenMic back.
void Window::offerReapply() {
    const std::unique_ptr<install::IRegistry> hklm = install::win32Registry(HKEY_LOCAL_MACHINE);
    const std::vector<install::Mic> mics = install::listMics(*hklm);
    std::vector<MicRow> rows;
    for (const install::Mic& m : install::micsNeedingReapply(*hklm, install::realInstallPaths({}, {}), mics))
        rows.push_back(rowOf(m));
    flow_.offerReapply(rows);
}

void Window::loadPrefs() {
    const std::wstring path = sys::dataDir() + kPrefsFile;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        tray_ = trayFromPrefs("");
        return;
    }
    char buf[256] = {};
    DWORD n = 0;
    ReadFile(f, buf, sizeof buf - 1, &n, nullptr);
    CloseHandle(f);
    tray_ = trayFromPrefs(std::string_view(buf, n));
    updates_ = update::readPrefs(std::string_view(buf, n));
}

void Window::savePrefs() const {
    // The data folder exists once OpenMic is installed; a copy that is not installed keeps the
    // setting for this run only.
    const std::wstring dir = sys::dataDir();
    if (dir.empty() || GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    const std::wstring path = dir + kPrefsFile;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    const std::string text = (tray_ ? "tray=1\r\n" : "tray=0\r\n") + update::prefsText(updates_);
    DWORD n = 0;
    WriteFile(f, text.data(), DWORD(text.size()), &n, nullptr);
    CloseHandle(f);
}

void Window::setTray(bool on) {
    tray_ = on;
    NOTIFYICONDATAW nid{sizeof nid};
    nid.hWnd = hwnd_;
    nid.uID = kTrayId;
    if (!on) {
        if (trayShown_) Shell_NotifyIconW(NIM_DELETE, &nid);
        trayShown_ = false;
        return;
    }
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
    nid.uCallbackMessage = kTrayMessage;
    nid.hIcon = HICON(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    wcscpy_s(nid.szTip, L"OpenMic");
    trayShown_ = Shell_NotifyIconW(trayShown_ ? NIM_MODIFY : NIM_ADD, &nid) != FALSE;
}

void Window::showFromOutside(bool openAppMenu) {
    if (IsIconic(hwnd_))
        ShowWindow(hwnd_, SW_RESTORE);
    else
        ShowWindow(hwnd_, SW_SHOW);
    SetForegroundWindow(hwnd_);
    if (openAppMenu && !flow_.modal()) flow_.openAppMenu();
}

// The tray icon's right-click menu: Windows' own popup, since it opens outside the window (and
// works with the keyboard and Narrator there as every tray menu does).
void Window::trayMenu() {
    enum : UINT { kOpen = 1, kPower, kStartup, kQuit };
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, kOpen, str::kTrayOpen);
    SetMenuDefaultItem(m, kOpen, FALSE);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (live_.model().params().enabled ? MF_CHECKED : 0), kPower, str::kTrayPower);
    if (host_.canStartWithWindows())
        AppendMenuW(m, MF_STRING | (host_.startsWithWindows() ? MF_CHECKED : 0), kStartup, str::kAppStartup);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, kQuit, str::kAppQuit);
    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd_);  // so the menu closes when the person clicks elsewhere
    const UINT pick = UINT(TrackPopupMenuEx(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, hwnd_, nullptr));
    PostMessageW(hwnd_, WM_NULL, 0, 0);
    DestroyMenu(m);
    switch (pick) {
    case kOpen: showFromOutside(false); break;
    case kPower: live_.model().togglePower(); break;
    case kStartup: host_.setStartWithWindows(!host_.startsWithWindows()); break;
    case kQuit: host_.quit(); break;
    default: break;
    }
}

void Window::pollElevated() {
    if (!elevated_ || WaitForSingleObject(elevated_, 0) != WAIT_OBJECT_0) return;
    DWORD code = 1;
    if (!GetExitCodeProcess(elevated_, &code)) code = 1;
    CloseHandle(elevated_);
    elevated_ = nullptr;
    // Closed while Windows worked: nothing more is queued, and only a failure brings the window
    // back (the person's audio may need them); a good result just lets the app end.
    if (closeWhenDone_) flow_.stopQueue();
    flow_.elevatedDone(int(code));
    if (closeWhenDone_) {
        closeWhenDone_ = false;
        if (flow_.sheet().kind == SheetKind::Problem)
            showFromOutside(false);
        else if (!tray_ || quitting_)
            DestroyWindow(hwnd_);
    }
}

void Window::endUpdate(UpdateEnd end, int exitCode) {
    staged_ = {};
    update::clearStaging(update::stagingDir());
    flow_.updateDone(end, exitCode);
}

void Window::pollUpdate() {
    if (!canUpdate_) return;
    if (installer_ && WaitForSingleObject(installer_, 0) == WAIT_OBJECT_0) {
        // Still here, so the new version did not take over: declined, or it failed.
        DWORD code = 1;
        if (!GetExitCodeProcess(installer_, &code)) code = 1;
        CloseHandle(installer_);
        installer_ = nullptr;
        endUpdate(UpdateEnd::Installer, int(code));
    }
    if (std::optional<update::Worker::Result> r = updater_.poll()) {
        if (r->wasCheck) {
            if (r->check == update::Check::Found && updates_.on) {
                release_ = r->release;
                const std::string v = update::versionText(release_.version);
                update::Hash own{};
                const bool same = update::sha256(embeddedDll(), own) && own == release_.filter;
                flow_.setUpdate(std::wstring(v.begin(), v.end()), !same);
            } else if (r->check == update::Check::UpToDate) {
                // Kept only when there is nothing new, so an update that waits is found again at the next start.
                updates_.checked = std::time(nullptr);
                savePrefs();
            }
        } else if (r->download == update::Download::Ok) {
            staged_ = std::move(r->exe);
            installer_ = update::startStaged(staged_);
            if (!installer_) endUpdate(UpdateEnd::NoDisk);
        } else {
            endUpdate(r->download == update::Download::NotOurs ? UpdateEnd::NotOurs
                      : r->download == update::Download::Disk  ? UpdateEnd::NoDisk
                                                               : UpdateEnd::NoDownload);
        }
    }
    if (nowSec() < nextCheck_ || updater_.busy() || installer_) return;
    nextCheck_ = nowSec() + kCheckEverySec;
    update::clearStaging(update::stagingDir());  // what the update that started this version left
    if (!flow_.updateReady() && update::checkDue(updates_, std::time(nullptr))) updater_.check(update::kUpdateKey, ownVersion());
}

// The id of the item with the keyboard focus, as the window shows it now.
int Window::focusedId() {
    if (flow_.sheetOpen()) return flow_.sheet().field ? acc::kField : acc::kPrimary;
    if (flow_.menuOpen()) return acc::kFlowRow + std::max(0, flow_.menu().hot);
    if (input_.menuOpen()) return acc::kVoiceRow + std::max(0, input_.menuHot());
    if (auto_.open()) return auto_.focus() == AutoButton::None ? acc::kAutoText : acc::kAutoButton + int(auto_.focus());
    const Focus f = input_.focus();
    switch (f.target) {
    case Target::Mic: return acc::kMic;
    case Target::Voice: return acc::kVoice;
    case Target::Auto: return acc::kAuto;
    case Target::AbA:
    case Target::AbB: return acc::kCompare;
    case Target::Power: return acc::kPower;
    case Target::Band: return acc::kBand + f.index;
    case Target::Stage: return acc::kStage + f.index;
    default: return 0;
    }
}

std::vector<AccItem> Window::accItems() {
    std::vector<AccItem> v;
    const int focus = focusedId();
    auto add = [&](AccItem it) {
        it.focused = it.id == focus;
        v.push_back(std::move(it));
    };
    if (flow_.sheetOpen()) {
        const OverlayGeometry g = overlayGeometry(gfx_, layout_, screen_.top, flow_.menu(), flow_.sheet());
        const SheetView sh = flow_.sheet();
        add({acc::kTitle, AccRole::Text, sh.title, g.map.sheetPanel});
        for (size_t i = 0; i < sh.body.size(); ++i) add({acc::kBody + int(i), AccRole::Text, sh.body[i], g.map.sheetPanel});
        if (sh.field) {
            AccItem f{acc::kField, AccRole::Edit, str::kAccVoiceName, g.map.field};
            f.text = sh.fieldText;
            add(f);
            if (!sh.fieldError.empty()) add({acc::kBody + 10, AccRole::Text, sh.fieldError, g.map.field});
        }
        if (!sh.secondary.empty()) add({acc::kSecondary, AccRole::Button, sh.secondary, g.map.secondary});
        if (!sh.primary.empty()) add({acc::kPrimary, AccRole::Button, sh.primary, g.map.primary});
        return v;
    }
    if (flow_.menuOpen()) {
        const MenuView mv = flow_.menu();
        const OverlayGeometry g = overlayGeometry(gfx_, layout_, screen_.top, mv, flow_.sheet());
        for (size_t i = 0; i < mv.rows.size() && i < g.map.menuRows.size(); ++i) {
            const MenuRow& r = mv.rows[i];
            AccItem it{acc::kFlowRow + int(i), AccRole::MenuItem, r.trail.empty() ? r.text : r.text + L", " + r.trail,
                       g.map.menuRows[i]};
            it.on = r.on;
            add(it);
        }
        return v;
    }
    if (auto_.open()) {
        accAuto(v);
        for (AccItem& it : v) it.focused = it.id == focus;
        return v;
    }
    const HitMap& m = input_.map();
    if (input_.menuOpen()) {
        const std::vector<VoiceEntry>& voices = live_.model().voices();
        for (size_t i = 0; i < m.menuItems.size() && i < voices.size(); ++i) {
            AccItem it{acc::kVoiceRow + int(i), AccRole::MenuItem, voices[i].name, m.menuItems[i]};
            it.on = i == live_.model().selectedVoice();
            add(it);
        }
        add({acc::kVoiceRow + int(voices.size()), AccRole::MenuItem, str::kSaveVoiceRow, m.menuSave});
        return v;
    }
    const TopBarState& top = screen_.top;
    add({acc::kMic, AccRole::Button, str::fill(str::kAccMic, L"{name}", top.micName), m.mic});
    const wchar_t* voice = !top.edited ? str::kAccVoice : top.byAuto ? str::kAccVoiceAuto : str::kAccVoiceEdited;
    add({acc::kVoice, AccRole::Button, str::fill(voice, L"{name}", top.voiceName), m.voice});
    add({acc::kAuto, AccRole::Button, str::kAccAuto, m.autoPill});
    AccItem compare{acc::kCompare, AccRole::Toggle, str::kAccCompare,
                    {m.abA.x, m.abA.y, m.abB.right() - m.abA.x, m.abA.h}};
    compare.on = live_.model().abBypassed();
    add(compare);
    AccItem power{acc::kPower, AccRole::Toggle, str::kAccPower, m.power};
    power.on = live_.model().params().enabled;
    add(power);
    const RectF more = titleBarLayout(layout_.width).more;
    add({acc::kMore, AccRole::Button, str::kAccMore, {more.left, more.top, more.right - more.left, more.bottom - more.top}});
    if (updateShown()) {
        const RectF u = titleBarLayout(layout_.width, true).update;
        add({acc::kUpdate, AccRole::Button, str::kUpdateButton, {u.left, u.top, u.right - u.left, u.bottom - u.top}});
    }
    const dsp::ChainParams& p = live_.model().params();
    for (int b = 0; b < 8; ++b) {
        if (!m.handleOn[size_t(b)]) continue;
        const dsp::BandParams& band = p.bands[size_t(b)];
        std::wstring label;
        for (const char* c = band.label; *c && c < band.label + sizeof band.label; ++c) label.push_back(wchar_t(*c));
        AccItem it{acc::kBand + b, AccRole::Range,
                   str::fill(str::fill(str::kAccBand, L"{name}", label), L"{freq}", fmtHz(band.freqHz)),
                   {m.handles[size_t(b)].x - kHandleGrabDip, m.handles[size_t(b)].y - kHandleGrabDip, 2.f * kHandleGrabDip,
                    2.f * kHandleGrabDip}};
        it.value = band.gainDb;
        it.min = -18.0;
        it.max = 18.0;
        it.smallStep = 0.5;
        it.largeStep = 3.0;
        add(it);
    }
    for (int i = 0; i < kStageCount; ++i) {
        const StageRange r = stageRange(Stage(i));
        AccItem it{acc::kStage + i, AccRole::Range, str::kAccStages[i], m.stages[size_t(i)]};
        it.value = live_.model().stageValue(Stage(i));
        it.min = r.min;
        it.max = r.max;
        it.smallStep = r.step;
        it.largeStep = r.step * 5.0;
        add(it);
    }
    return v;
}

void Window::accAuto(std::vector<AccItem>& v) const {
    const AutoView s = auto_.view();
    const AutoMap& m = screen_.autoMap;
    const Rect all{kS7, layout_.top.bottom(), layout_.width - 2.f * kS7, layout_.height - layout_.top.bottom()};
    std::wstring text = s.stage == AutoStage::Refused   ? s.title + L" " + s.body
                        : s.stage == AutoStage::Working ? std::wstring(str::kAutoWorking)
                        : s.stage == AutoStage::Result
                            ? std::wstring(str::kAutoBefore) + L": " + s.beforeLine + L" " + str::kAutoAfter + L": " + s.afterLine
                            : std::wstring(str::kAutoFoot) + L" " + str::kAutoLine;
    if (s.stage == AutoStage::Result && !s.note.empty()) text += L" " + s.note;
    v.push_back({acc::kAutoText, AccRole::Text, text, all});
    for (const AutoButton b : auto_.buttons()) {
        const bool play = b == AutoButton::PlayBefore || b == AutoButton::PlayAfter;
        AccItem it{acc::kAutoButton + int(b), play ? AccRole::Toggle : AccRole::Button,
                   b == AutoButton::PlayBefore  ? str::kAccPlayBefore
                   : b == AutoButton::PlayAfter ? str::kAccPlayAfter
                                                : autoLabel(b),
                   m[b]};
        it.on = play && s.playing == b;
        v.push_back(std::move(it));
    }
}

void Window::accInvoke(int id) {
    if (id > acc::kAutoButton) return auto_.press(AutoButton(id - acc::kAutoButton));
    if (id == acc::kAuto) return onAction(Action::Auto);
    if (id == acc::kPrimary) return flow_.confirm();
    if (id == acc::kSecondary) return flow_.cancel();
    if (id >= acc::kFlowRow && id < acc::kTitle) return flow_.chooseRow(id - acc::kFlowRow);
    if (id >= acc::kVoiceRow && id < acc::kFlowRow) return onAction(input_.pickMenuRow(id - acc::kVoiceRow));
    if (id == acc::kMic) return flow_.openMicMenu();
    if (id == acc::kVoice) return input_.openVoiceMenu();
    if (id == acc::kMore) return flow_.openAppMenu();
    if (id == acc::kUpdate) return flow_.askUpdate();
}

void Window::accToggle(int id) {
    if (id > acc::kAutoButton) return auto_.press(AutoButton(id - acc::kAutoButton));
    if (id == acc::kCompare) live_.model().toggleAB();
    if (id == acc::kPower) live_.model().togglePower();
}

void Window::accSetRange(int id, double value) {
    UiModel& model = live_.model();
    if (id >= acc::kBand && id < acc::kBand + 8) {
        const int b = id - acc::kBand;
        model.selectBand(b);
        model.dragBand(b, model.params().bands[size_t(b)].freqHz, float(value));
    } else if (id >= acc::kStage && id < acc::kStage + kStageCount) {
        model.setStageValue(Stage(id - acc::kStage), float(value));
    }
}

void Window::accSetText(int id, const std::wstring& text) {
    if (id == acc::kField) flow_.setFieldText(text);
}

// The first mic OpenMic is on, else the first capture mic Windows lists; the mic menu changes it.
void Window::pickStartMic() {
    flow_.refreshMics();
    if (!flow_.selectStartMic()) live_.selectMic(L"", str::kNoMic);
}

void Window::resize() {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    const float s = scale();
    gfx_.resize(UINT(rc.right), UINT(rc.bottom), 96.f * s);
    if (rc.right > 0 && rc.bottom > 0) layout_ = computeLayout(rc.right / s, rc.bottom / s, s);
}

void Window::frame(bool isVisible) {
    rail_.showUpdate(updateShown());
    live_.expectSoon(autoSoon_ || hold_.starting());
    live_.frame(nowSec(), isVisible);
    const MicRow* mic = flow_.selectedMic();
    hold_.tick(nowSec(), isVisible, live_.model().mic(), mic && mic->kind == MicKind::Ours, live_.hearing());
    const AutoStage was = auto_.stage();
    auto_.tick(nowSec(), isVisible);
    if (auto_.stage() != was) tellFocus();
    if (!isVisible) return;
    screen_ = live_.screen();
    screen_.top.namesOnly = auto_.open();
    screen_.autoView = auto_.view();
    if (auto_.open()) {
        screen_.autoMap = autoGeometry(gfx_, layout_, screen_.autoView).map;
        auto_.setMap(screen_.autoMap);
    }
    const Hit hot = input_.dragging() ? input_.pressed() : input_.hover();
    // While the menu is open its picker stays lit, as if pressed.
    screen_.top.hot = input_.menuOpen()                     ? TopHot::Voice
                      : flow_.menu().kind == MenuKind::Mic ? TopHot::Mic
                      : flow_.modal() || auto_.open()       ? TopHot::None
                                                            : topHot(hot);
    screen_.menu.open = input_.menuOpen();
    screen_.menu.hot = input_.menuHot();
    screen_.hoverBand = hot.target == Target::Band ? hot.index : -1;
    screen_.hotStage = hot.target == Target::Stage ? hot.index : -1;
    input_.setMap(buildHitMap(gfx_, layout_, screen_.top, screen_.menu, screen_.params, screen_.fs));
    if (flow_.modal()) flow_.setMap(overlayGeometry(gfx_, layout_, screen_.top, flow_.menu(), flow_.sheet()).map);
    render();
}

void Window::render() {
    if (!gfx_.ready() && !gfx_.handleDeviceLost()) return;
    if (layout_.width <= 0.f || layout_.height <= 0.f) return;
    gfx_.dc()->BeginDraw();
    drawScreen(gfx_, layout_, screen_, {&rail_, bool(IsZoomed(hwnd_)), &cache_});
    if (!screen_.top.powerOn && !auto_.open()) drawPowerOffVeil(gfx_, layout_);
    if (!live_.hearing() && !auto_.open()) {
        const MicRow* mic = flow_.selectedMic();
        drawNotHearing(gfx_, layout_, waitingText(mic ? mic->kind : MicKind::Ours, hold_.says()));
    }
    if (input_.focusVisible() && !flow_.modal() && !auto_.open()) drawFocus();
    rail_.drawMore(gfx_, layout_.width, moreHot_ || flow_.menu().kind == MenuKind::App);
    rail_.drawUpdate(gfx_, layout_.width, layout_.scale, updateHot_);
    const bool caret = std::fmod(nowSec(), 2.0 * kCaretBlinkSec) < kCaretBlinkSec;
    drawOverlay(gfx_, layout_, screen_.top, flow_.menu(), flow_.sheet(), flow_.sheetHot(), caret, nowSec());
    gfx_.present();
}

// Keyboard focus: a mist ring 4 DIP outside the focused control (a circle around a band handle).
void Window::drawFocus() {
    const Focus f = input_.focus();
    const HitMap& m = input_.map();
    ID2D1Brush* ring = gfx_.brush(kMist, 0.7f);
    ID2D1DeviceContext* dc = gfx_.dc();
    auto box = [&](const Rect& r) {
        dc->DrawRoundedRectangle({{r.x - 4.f, r.y - 4.f, r.right() + 4.f, r.bottom() + 4.f}, 6.f, 6.f}, ring, 1.5f);
    };
    switch (f.target) {
    case Target::Mic: box(m.mic); break;
    case Target::Auto: box(m.autoPill); break;
    case Target::AbA: box(m.abA); break;
    case Target::AbB: box(m.abB); break;
    case Target::Power: box(m.power); break;
    case Target::Voice: box(m.voice); break;
    case Target::Stage:
        if (f.index >= 0 && f.index < kStageCount) {
            Rect r = layout_.faces[size_t(f.index)];
            r.h = stageRows(r, layout_.scale).bottom - r.y;
            box(r);
        }
        break;
    case Target::Band:
        if (f.index >= 0 && f.index < 8 && m.handleOn[size_t(f.index)]) {
            const Point p = m.handles[size_t(f.index)];
            dc->DrawEllipse({{p.x, p.y}, 17.f, 17.f}, ring, 1.5f);
        }
        break;
    default: break;
    }
}

void Window::onAction(Action action) {
    switch (action) {
    case Action::OpenMicMenu: flow_.openMicMenu(); break;
    case Action::SaveVoice: flow_.askVoiceName(); break;
    case Action::Auto:
        // Settings on a mic without OpenMic would change nothing anyone hears: add it first.
        if (const MicRow* mic = flow_.selectedMic(); mic && mic->kind == MicKind::Ours) {
            input_.pointerLeave();
            auto_.start(nowSec());
        } else {
            flow_.openMicMenu();
        }
        break;
    case Action::None: break;
    }
}

// Narrator follows the keyboard focus.
void Window::tellFocus() {
    if (const int id = focusedId(); id != accFocus_ && uia_) {
        accFocus_ = id;
        uia_->focusChanged(id);
    }
}

LRESULT Window::handle(UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT result = 0;
    if (rail_.handleMessage(hwnd_, msg, wParam, lParam, &result)) return result;
    switch (msg) {
    case WM_SIZE:
        resize();
        if (visible()) frame(true);  // during a live resize the loop does not run
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd_, &ps);
        EndPaint(hwnd_, &ps);
        if (visible()) frame(true);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_GETMINMAXINFO: {
        auto* mm = reinterpret_cast<MINMAXINFO*>(lParam);
        const float s = hwnd_ ? scale() : float(GetDpiForSystem()) / 96.f;
        mm->ptMinTrackSize = {LONG(kMinWidthDip * s), LONG(kMinHeightDip * s)};
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const Point p = dip(lParam);
        if (flow_.modal()) {
            const bool appMenu = flow_.menu().kind == MenuKind::App;
            flow_.pointerDown(p.x, p.y);
            // A click on the cap of the open app menu closes it (pointerDown did) and stays closed.
            if (!appMenu && !flow_.modal() && overMore(p)) flow_.openAppMenu();
            return 0;
        }
        if (overMore(p)) {
            flow_.openAppMenu();
            return 0;
        }
        if (overUpdate(p)) {
            flow_.askUpdate();
            return 0;
        }
        if (auto_.open()) {
            auto_.pointerDown(p.x, p.y);
            return 0;
        }
        SetCapture(hwnd_);
        onAction(input_.pointerDown(p.x, p.y, (wParam & MK_SHIFT) != 0));
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        const Point p = dip(lParam);
        if (flow_.modal() || overMore(p) || overUpdate(p)) return 0;
        // Two quick clicks on Before or After are two clicks.
        if (auto_.open())
            auto_.pointerDown(p.x, p.y);
        else
            input_.doubleClick(p.x, p.y);
        return 0;
    }
    case WM_LBUTTONUP: {
        const Point p = dip(lParam);
        input_.pointerUp(p.x, p.y);
        if (GetCapture() == hwnd_) ReleaseCapture();
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (input_.dragging()) input_.pointerUp(0.f, 0.f);
        return 0;
    case WM_MOUSEMOVE: {
        if (!trackingLeave_) {
            TRACKMOUSEEVENT t{sizeof t, TME_LEAVE, hwnd_, 0};
            trackingLeave_ = TrackMouseEvent(&t) != FALSE;
        }
        const Point p = dip(lParam);
        moreHot_ = overMore(p);
        updateHot_ = overUpdate(p) && !flow_.modal();
        if (flow_.modal() && !input_.dragging()) {
            flow_.pointerMove(p.x, p.y);
            const MenuView mv = flow_.menu();
            cursor_ = (mv.kind != MenuKind::None && mv.hot >= 0) || flow_.sheetHot() ? Cursor::Hand : Cursor::Arrow;
            return 0;
        }
        if (auto_.open())
            cursor_ = auto_.pointerMove(p.x, p.y) || moreHot_ ? Cursor::Hand : Cursor::Arrow;
        else
            cursor_ = moreHot_ || updateHot_ ? Cursor::Hand : input_.pointerMove(p.x, p.y);
        return 0;
    }
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        moreHot_ = updateHot_ = false;
        input_.pointerLeave();
        return 0;
    case WM_MOUSEWHEEL: {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        ScreenToClient(hwnd_, &pt);
        // Precision touchpads send fractions of a notch; they add up to whole notches.
        wheelRest_ += GET_WHEEL_DELTA_WPARAM(wParam);
        const int notches = wheelRest_ / WHEEL_DELTA;
        wheelRest_ -= notches * WHEEL_DELTA;
        const float s = scale();
        if (notches && !flow_.modal() && !auto_.open())
            input_.wheel(pt.x / s, pt.y / s, notches, (GET_KEYSTATE_WPARAM(wParam) & MK_SHIFT) != 0);
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) {
            const wchar_t* id = cursor_ == Cursor::Hand     ? IDC_HAND
                                : cursor_ == Cursor::Move   ? IDC_SIZEALL
                                : cursor_ == Cursor::UpDown ? IDC_SIZENS
                                                            : IDC_ARROW;
            SetCursor(LoadCursorW(nullptr, id));
            return TRUE;
        }
        break;
    case WM_KEYDOWN:
        if (flow_.modal())
            flow_.key(int(wParam));
        else if (auto_.open())
            auto_.key(int(wParam), GetKeyState(VK_SHIFT) < 0);
        else
            onAction(input_.key(int(wParam), GetKeyState(VK_SHIFT) < 0));
        tellFocus();
        return 0;
    case WM_CHAR:
        if (flow_.sheetOpen()) flow_.typeChar(wchar_t(wParam));
        return 0;
    case WM_GETOBJECT:
        if (LONG(lParam) == LONG(UiaRootObjectId) && uia_)
            return UiaReturnRawElementProvider(hwnd_, wParam, lParam, uia_->provider());
        break;
    case kTrayMessage:
        switch (LOWORD(lParam)) {
        case WM_LBUTTONUP: showFromOutside(false); break;
        case WM_RBUTTONUP:
        case WM_CONTEXTMENU: trayMenu(); break;
        default: break;
        }
        return 0;
    case WM_SHOWWINDOW:
        // Hidden: write what is pending now rather than in 500 ms.
        if (!wParam) live_.model().flush();
        break;
    case WM_CLOSE:
        // B is momentary (D3): closing goes back to A, and any change still pending is written.
        auto_.leave();
        if (live_.model().abBypassed()) live_.model().toggleAB();
        live_.model().flush();
        // With the tray on, close hides the window; Quit (or the installer) ends it. An add or
        // remove still running keeps the window to report how it went.
        if (elevated_) {
            closeWhenDone_ = true;
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        }
        if (tray_ && !quitting_) {
            ShowWindow(hwnd_, SW_HIDE);
            return 0;
        }
        DestroyWindow(hwnd_);
        return 0;
    case WM_DESTROY:
        if (uia_) uia_->detach();
        setTray(false);
        PostQuitMessage(0);
        return 0;
    default:
        if (msg == quitMessage() && msg != 0) {
            host_.quit();
            return 0;
        }
        if (msg == showMessage() && msg != 0) {
            showFromOutside(false);
            return 0;
        }
        if (msg == taskbarCreated_ && msg != 0 && tray_) {
            trayShown_ = false;  // Explorer restarted: the icon is gone
            setTray(true);
            return 0;
        }
        break;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

void Window::loop() {
    for (;;) {
        const bool shown = visible();
        DWORD wait = kHiddenWaitMs;
        if (shown) {
            const double due = lastFrame_ + kFrameSec - nowSec();
            wait = due <= 0.0 ? 0 : DWORD(std::ceil(due * 1000.0));
        }
        const DWORD handles = elevated_ ? 1 : 0;
        MsgWaitForMultipleObjectsEx(handles, handles ? &elevated_ : nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!hwnd_ || !IsWindow(hwnd_)) return;
        pollElevated();
        pollUpdate();
        const double now = nowSec();
        if (!visible()) {
            frame(false);
        } else if (now - lastFrame_ >= kFrameSec - 0.001) {
            lastFrame_ = now;
            frame(true);
        }
    }
}

}  // namespace

int runWindow(HINSTANCE instance, int show, bool startup) {
    const SingleInstance instance1(kInstanceMutex);
    if (!instance1.first()) {
        // Started again (a second click, or sign-in while it runs): the open window comes forward.
        if (!startup) focusFirstInstance(kClassName);
        return 0;
    }
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int code = 0;
    {
        Window w;
        if (w.create(instance, show, startup))
            w.loop();
        else
            code = 1;
    }
    if (SUCCEEDED(com)) CoUninitialize();
    return code;
}

}  // namespace om::app
