#include "app/ui/flow.h"

#include "app/ui/model.h"
#include "app/ui/strings.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>

namespace om::ui {

namespace {

bool inside(const Rect& r, float x, float y) { return x >= r.x && x < r.right() && y >= r.y && y < r.bottom(); }

bool sameGuid(const std::wstring& a, const std::wstring& b) {
    return !a.empty() && CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, TRUE) == CSTR_EQUAL;
}

// A voice file keeps at most this many UTF-8 bytes of its name (MicMeta::voice less its NUL).
constexpr int kMaxNameBytes = 31;

int utf8Bytes(const std::wstring& s) {
    return s.empty() ? 0 : WideCharToMultiByte(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0, nullptr, nullptr);
}

// Names Windows keeps for devices, whatever follows a dot.
bool reservedName(const std::wstring& name) {
    const std::wstring stem = name.substr(0, name.find(L'.'));
    for (const wchar_t* dev : {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"COM5", L"COM6",
                               L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6",
                               L"LPT7", L"LPT8", L"LPT9"})
        if (CompareStringOrdinal(stem.c_str(), -1, dev, -1, TRUE) == CSTR_EQUAL) return true;
    return false;
}

// What an add-mic or remove-mic exit code (install::ExitCode) means for the person.
std::wstring exitText(int code) {
    switch (code) {
    case 10: return str::kProblemFolder;
    case 13: return str::kProblemGone;
    case 14: return str::kProblemUndone;
    case 15: return str::kProblemDirty;
    case 16: return str::kProblemAudioDown;
    default: return str::fill(str::kProblemOther, L"{n}", std::to_wstring(code));
    }
}

// What an --elevated install exit code means for the person.
std::wstring installExitText(int code) {
    switch (code) {
    case 6: return str::kInstallUndone;
    case 7: return str::kInstallDirty;
    case 8:
    case 11: return str::kProblemAudioDown;
    case 10: return str::kInstallFolder;
    case 20: return str::kInstallAppOpen;
    default: return str::fill(str::kInstallOther, L"{n}", std::to_wstring(code));
    }
}

// Exit code 19: the administrator prompt was declined in the elevated child; 0: done.
constexpr int kExitCancelled = 19;

}  // namespace

std::wstring updateExitText(int code) {
    switch (code) {
    case 6:
    case 7:
    case 8:
    case 10:
    case 11:
    case 20: return installExitText(code);
    default: return str::fill(str::kUpdateOther, L"{n}", std::to_wstring(code));
    }
}

bool trayFromPrefs(std::string_view text) { return text.find("tray=0") == std::string_view::npos; }

const wchar_t* notHearingText(MicKind k) {
    switch (k) {
    case MicKind::Free: return str::kNotAdded;
    case MicKind::NotSupported: return str::kNotSupportedHere;
    case MicKind::Ours: break;
    }
    return str::kNotHearing;
}

void Flow::refreshMics() {
    mics_ = host_.listMics();
    if (!selectedMic()) selected_.clear();
}

const MicRow* Flow::selectedMic() const {
    for (const MicRow& m : mics_)
        if (sameGuid(m.guid, selected_)) return &m;
    return nullptr;
}

bool Flow::selectStartMic() {
    const MicRow* pick = nullptr;
    for (const MicRow& m : mics_)
        if (!pick && m.kind == MicKind::Ours) pick = &m;
    if (!pick && !mics_.empty()) pick = &mics_.front();
    if (!pick) return false;
    selected_ = pick->guid;
    host_.selectMic(*pick);
    return true;
}

void Flow::openMicMenu() {
    refreshMics();
    menu_ = MenuKind::Mic;
    hot_ = -1;
    for (size_t i = 0; i < mics_.size(); ++i)
        if (sameGuid(mics_[i].guid, selected_)) hot_ = int(i);
}

void Flow::openAppMenu() {
    menu_ = MenuKind::App;
    hot_ = -1;
}

void Flow::closeMenu() {
    menu_ = MenuKind::None;
    hot_ = -1;
}

MenuView Flow::menu() {
    MenuView v;
    v.kind = menu_;
    v.hot = hot_;
    if (menu_ == MenuKind::Mic) {
        for (const MicRow& m : mics_) {
            MenuRow r;
            r.text = m.name;
            r.on = sameGuid(m.guid, selected_);
            if (m.kind == MicKind::NotSupported) {
                r.dim = true;
                r.trail = str::kMicNotSupported;
            } else if (m.kind == MicKind::Free) {
                r.trail = str::kMicAdd;
            }
            v.rows.push_back(std::move(r));
        }
        const MicRow* sel = selectedMic();
        if (sel && sel->kind == MicKind::Ours) v.rows.push_back({str::kMicRemoveRow, L"", false, false, true});
    } else if (menu_ == MenuKind::App) {
        // The host is asked each time, so the rows always show what is set now.
        FlowHost& host = host_;
        if (updateReady()) v.rows.push_back({str::fill(str::kAppUpdateTo, L"{n}", update_)});
        v.rows.push_back({str::kAppTray, L"", host.trayOn(), false, updateReady()});
        if (host.canStartWithWindows()) v.rows.push_back({str::kAppStartup, L"", host.startsWithWindows(), false, false});
        if (host.canUpdate()) v.rows.push_back({str::kAppUpdates, L"", host.updatesOn(), false, false});
        v.rows.push_back({str::kAppAbout, L"", false, false, true});
        if (host.trayOn()) v.rows.push_back({str::kAppQuit, L"", false, false, false});
        v.rows.push_back({str::kAppUninstall, L"", false, false, true});
    }
    return v;
}

void Flow::chooseRow(int row) {
    const MenuView v = menu();
    if (row < 0 || row >= int(v.rows.size())) return;
    const MenuKind kind = menu_;
    closeMenu();
    if (kind == MenuKind::App) return appRow(v.rows[size_t(row)].text);
    if (row == int(mics_.size())) {  // "Take OpenMic off this mic"
        if (const MicRow* sel = selectedMic()) {
            target_ = *sel;
            sheet_ = SheetKind::RemoveMic;
        }
        return;
    }
    const MicRow m = mics_[size_t(row)];
    switch (m.kind) {
    case MicKind::Ours:
        selected_ = m.guid;
        host_.selectMic(m);
        break;
    case MicKind::Free:
        target_ = m;
        sheet_ = host_.isInstalled() ? SheetKind::AddMic : SheetKind::Install;
        break;
    case MicKind::NotSupported:
        target_ = m;
        sheet_ = SheetKind::NotSupported;
        break;
    }
}

void Flow::appRow(const std::wstring& t) {
    if (t == str::kAppTray) {
        host_.setTray(!host_.trayOn());
    } else if (t == str::kAppStartup) {
        const bool on = !host_.startsWithWindows();
        if (!host_.setStartWithWindows(on))
            problem(str::kAppStartup, str::fill(str::kStartupFailed, L"{n}", std::to_wstring(GetLastError())));
    } else if (t == str::kAppUpdates) {
        host_.setUpdates(!host_.updatesOn());
        if (!host_.updatesOn()) update_.clear();
    } else if (updateReady() && t == str::fill(str::kAppUpdateTo, L"{n}", update_)) {
        askUpdate();
    } else if (t == str::kAppAbout) {
        sheet_ = SheetKind::About;
    } else if (t == str::kAppQuit) {
        host_.quit();
    } else if (t == str::kAppUninstall) {
        sheet_ = SheetKind::Uninstall;
    }
}

void Flow::askVoiceName() {
    closeMenu();
    name_.clear();
    nameError_.clear();
    sheet_ = SheetKind::SaveVoice;
}

void Flow::offerReapply(const std::vector<MicRow>& mics) {
    if (mics.empty()) return;
    reapply_ = mics;
    sheet_ = SheetKind::Reapply;
}

SheetView Flow::sheet() const {
    SheetView s;
    s.kind = sheet_;
    const std::wstring& name = target_.name;
    switch (sheet_) {
    case SheetKind::None: break;
    case SheetKind::Install:
        s.title = str::kInstallTitle;
        s.body = {str::kInstallBody, str::kInstallUpdates, str::kPermission};
        s.primary = str::kInstallButton;
        s.secondary = str::kCancel;
        break;
    case SheetKind::AddMic:
        s.title = str::kAddTitle;
        s.body = {str::fill(str::kAddBody, L"{name}", name), str::kPermission};
        s.primary = str::kAddButton;
        s.secondary = str::kCancel;
        break;
    case SheetKind::RemoveMic:
        s.title = str::kRemoveTitle;
        s.body = {str::fill(str::kRemoveBody, L"{name}", name), str::kPermission};
        s.primary = str::kRemoveButton;
        s.secondary = str::kCancel;
        s.danger = true;
        break;
    case SheetKind::NotSupported:
        s.title = str::kUnsupportedTitle;
        s.body = {str::fill(str::kUnsupportedBody, L"{name}", name)};
        s.primary = str::kClose;
        break;
    case SheetKind::Update:
        s.title = str::fill(str::kUpdateTitle, L"{n}", update_);
        s.body = {str::kUpdateDrops, str::kUpdateBody, str::kPermission};
        s.primary = str::kUpdateButton;
        s.secondary = str::kNotNow;
        break;
    case SheetKind::Working:
        if (updating_) {
            s.title = str::kUpdatingTitle;
            s.body = {str::kUpdateBody};
            break;
        }
        s.title = op_ == Op::Remove ? str::kRemovingTitle : op_ == Op::Install ? str::kInstallingTitle : str::kAddingTitle;
        s.body = {str::fill(str::kWorkingBody, L"{name}", name)};
        break;
    case SheetKind::Problem:
        s.title = problemTitle_;
        s.body = {problemText_};
        s.primary = str::kClose;
        break;
    case SheetKind::SaveVoice:
        s.title = str::kSaveTitle;
        s.body = {str::kSaveBody};
        s.field = true;
        s.fieldText = name_;
        s.fieldError = nameError_;
        s.primary = str::kSaveButton;
        s.secondary = str::kCancel;
        break;
    case SheetKind::Reapply: {
        std::wstring names;
        for (size_t i = 0; i < reapply_.size(); ++i)
            names += (i == 0 ? L"" : i + 1 == reapply_.size() ? L" and " : L", ") + reapply_[i].name;
        s.title = reapply_.size() == 1 ? std::wstring(str::kReapplyTitleOne)
                                       : str::fill(str::kReapplyTitleMany, L"{n}", std::to_wstring(reapply_.size()));
        s.body = {str::fill(str::kReapplyBody, L"{name}", names), str::kPermission};
        s.primary = str::kReapplyButton;
        s.secondary = str::kNotNow;
        break;
    }
    case SheetKind::About:
        s.title = str::kAboutTitle;
        s.body = {str::fill(str::kAboutVersion, L"{n}", str::kVersion), str::kAboutRights, str::kAboutGpl, str::kAboutFont};
        s.primary = str::kClose;
        break;
    case SheetKind::Uninstall:
        s.title = str::kUninstallTitle;
        s.body = {str::kUninstallBody, str::kPermission};
        s.primary = str::kUninstallButton;
        s.secondary = str::kCancel;
        s.danger = true;
        break;
    }
    return s;
}

void Flow::problem(std::wstring title, std::wstring text) {
    problemTitle_ = std::move(title);
    problemText_ = std::move(text);
    sheet_ = SheetKind::Problem;
}

void Flow::setUpdate(std::wstring version, bool filterChanges) {
    if (updating_) return;
    update_ = std::move(version);
    updateDrops_ = filterChanges;
}

void Flow::askUpdate() {
    if (!updateReady() || sheetOpen()) return;
    closeMenu();
    if (updateDrops_)
        sheet_ = SheetKind::Update;
    else
        beginUpdate();
}

void Flow::beginUpdate() {
    updating_ = true;
    sheet_ = SheetKind::Working;
    host_.startUpdate();
}

void Flow::updateDone(UpdateEnd end, int exitCode) {
    updating_ = false;
    sheet_ = SheetKind::None;
    switch (end) {
    case UpdateEnd::NoDownload: return problem(str::kUpdateFailedTitle, str::kUpdateNoDownload);
    case UpdateEnd::NotOurs: return problem(str::kUpdateFailedTitle, str::kUpdateNotOurs);
    case UpdateEnd::NoDisk: return problem(str::kUpdateFailedTitle, str::kUpdateNoDisk);
    case UpdateEnd::Installer:
        if (exitCode != 0 && exitCode != kExitCancelled) problem(str::kUpdateFailedTitle, updateExitText(exitCode));
        return;
    }
}

void Flow::startAdd(const MicRow& m) {
    target_ = m;
    op_ = Op::Add;
    bool cancelled = false;
    if (host_.startElevated(L"--elevated add-mic " + m.guid, cancelled)) {
        waiting_ = true;
        sheet_ = SheetKind::Working;
        return;
    }
    queue_.clear();
    if (cancelled) {
        sheet_ = SheetKind::None;
        return;
    }
    problem(str::kProblemAddTitle, str::fill(str::kProblemStart, L"{n}", std::to_wstring(GetLastError())));
}

// The next mic of a re-apply, or the end of it.
void Flow::runNext() {
    if (queue_.empty()) {
        sheet_ = SheetKind::None;
        return;
    }
    const MicRow m = queue_.front();
    queue_.erase(queue_.begin());
    startAdd(m);
}

void Flow::confirm() {
    switch (sheet_) {
    case SheetKind::Install: {
        op_ = Op::Install;
        bool cancelled = false;
        if (host_.startElevated(L"--elevated install", cancelled)) {
            waiting_ = true;
            sheet_ = SheetKind::Working;
        } else if (cancelled) {
            sheet_ = SheetKind::None;
        } else {
            problem(str::kProblemInstallTitle, str::fill(str::kProblemStart, L"{n}", std::to_wstring(GetLastError())));
        }
        break;
    }
    case SheetKind::AddMic: startAdd(target_); break;
    case SheetKind::RemoveMic: {
        op_ = Op::Remove;
        bool cancelled = false;
        if (host_.startElevated(L"--elevated remove-mic " + target_.guid, cancelled)) {
            waiting_ = true;
            sheet_ = SheetKind::Working;
        } else if (cancelled) {
            sheet_ = SheetKind::None;
        } else {
            problem(str::kProblemRemoveTitle, str::fill(str::kProblemStart, L"{n}", std::to_wstring(GetLastError())));
        }
        break;
    }
    case SheetKind::Reapply:
        queue_ = reapply_;
        reapply_.clear();
        runNext();
        break;
    case SheetKind::SaveVoice: {
        if (name_.empty()) {
            nameError_ = str::kSaveEmpty;
            break;
        }
        bool taken = false;
        for (const VoiceEntry& v : model_.voices())
            taken = taken || CompareStringOrdinal(v.name.c_str(), int(v.name.size()), name_.c_str(), int(name_.size()),
                                                  TRUE) == CSTR_EQUAL;
        if (taken) {
            nameError_ = str::kSaveTaken;
            break;
        }
        const bool badChar = std::any_of(name_.begin(), name_.end(), [](wchar_t c) { return std::wcschr(L"\\/:*?\"<>|", c); });
        if (badChar || name_.front() == L' ' || name_.back() == L' ' || name_.back() == L'.') {
            nameError_ = str::kSaveBad;
            break;
        }
        if (reservedName(name_)) {
            nameError_ = str::kSaveReserved;
            break;
        }
        if (!model_.saveAsNewVoice(name_)) {
            nameError_ = str::kSaveFailed;
            break;
        }
        sheet_ = SheetKind::None;
        break;
    }
    case SheetKind::Uninstall:
        if (host_.startUninstall()) {
            sheet_ = SheetKind::None;
        } else {
            problem(str::kUninstallTitle, str::fill(str::kUninstallFailed, L"{n}", std::to_wstring(GetLastError())));
        }
        break;
    case SheetKind::Update: beginUpdate(); break;
    case SheetKind::Working: break;  // nothing to press while Windows works
    case SheetKind::NotSupported:
    case SheetKind::Problem:
    case SheetKind::About:
    case SheetKind::None: sheet_ = SheetKind::None; break;
    }
}

void Flow::cancel() {
    if (menuOpen()) return closeMenu();
    if (sheet_ == SheetKind::Working) return;  // the change is already running
    reapply_.clear();
    sheet_ = SheetKind::None;
}

void Flow::setFieldText(const std::wstring& text) {
    if (sheet_ != SheetKind::SaveVoice) return;
    name_.clear();
    for (wchar_t c : text) typeChar(c);
    nameError_.clear();
}

void Flow::typeChar(wchar_t c) {
    if (sheet_ != SheetKind::SaveVoice) return;
    if (c == L'\b') {
        if (!name_.empty()) name_.pop_back();
    } else if (c == L' ' && name_.empty()) {
        return;  // the Space that opened the sheet, or a leading space no name may have
    } else if (c >= 0x20 && c != 0x7F && utf8Bytes(name_ + c) <= kMaxNameBytes) {
        name_.push_back(c);
    } else {
        return;
    }
    nameError_.clear();
}

void Flow::elevatedDone(int exitCode) {
    waiting_ = false;
    if (op_ == Op::Install) {
        op_ = Op::Add;
        refreshMics();
        if (exitCode == 0) {
            // Installed: the mic that asked for it gets its own confirm, as any add does.
            sheet_ = SheetKind::AddMic;
            return;
        }
        problem(str::kProblemInstallTitle, installExitText(exitCode));
        return;
    }
    const MicRow did = target_;
    refreshMics();
    if (exitCode == 0) {
        for (const MicRow& m : mics_)
            if (sameGuid(m.guid, did.guid)) {
                // After an add the mic is the one being edited; after a remove it stays selected,
                // now plain again.
                selected_ = m.guid;
                host_.selectMic(m);
                if (op_ == Op::Add) host_.clearChainFailed();
            }
        return runNext();
    }
    queue_.clear();
    if (exitCode == kExitCancelled) {
        sheet_ = SheetKind::None;
        return;
    }
    problem(op_ == Op::Remove ? str::kProblemRemoveTitle : str::kProblemAddTitle, exitText(exitCode));
}

void Flow::pointerDown(float x, float y) {
    if (menuOpen()) {
        for (size_t i = 0; i < map_.menuRows.size(); ++i)
            if (inside(map_.menuRows[i], x, y)) return chooseRow(int(i));
        if (!inside(map_.menuPanel, x, y)) closeMenu();
        return;
    }
    if (!sheetOpen()) return;
    const SheetView s = sheet();
    if (!s.primary.empty() && inside(map_.primary, x, y)) return confirm();
    if (!s.secondary.empty() && inside(map_.secondary, x, y)) return cancel();
    // Outside the sheet: the same as Cancel (a sheet with one button closes).
    if (!inside(map_.sheetPanel, x, y) && sheet_ != SheetKind::Working) {
        if (s.secondary.empty())
            confirm();
        else
            cancel();
    }
}

void Flow::pointerMove(float x, float y) {
    sheetHot_ = 0;
    if (sheetOpen() && !menuOpen()) {
        const SheetView s = sheet();
        if (!s.primary.empty() && inside(map_.primary, x, y)) sheetHot_ = 1;
        if (!s.secondary.empty() && inside(map_.secondary, x, y)) sheetHot_ = 2;
        return;
    }
    if (!menuOpen()) return;
    hot_ = -1;
    for (size_t i = 0; i < map_.menuRows.size(); ++i)
        if (inside(map_.menuRows[i], x, y)) hot_ = int(i);
}

void Flow::key(int vk) {
    if (menuOpen()) {
        const int n = int(menu().rows.size());
        switch (vk) {
        case VK_ESCAPE:
        case VK_TAB: closeMenu(); break;
        case VK_UP: hot_ = hot_ < 0 ? n - 1 : std::max(0, hot_ - 1); break;
        case VK_DOWN: hot_ = std::min(n - 1, hot_ + 1); break;
        case VK_RETURN:
        case VK_SPACE:
            if (hot_ < 0)
                closeMenu();
            else
                chooseRow(hot_);
            break;
        default: break;
        }
        return;
    }
    if (!sheetOpen()) return;
    switch (vk) {
    case VK_ESCAPE:
        if (sheet().secondary.empty())
            confirm();
        else
            cancel();
        break;
    case VK_RETURN: confirm(); break;
    default: break;
    }
}

}  // namespace om::ui
