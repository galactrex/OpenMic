#pragma once
// The parts of the OpenMic window that sit above the live screen: the mic menu, the app menu and
// the sheets (a confirm before Windows asks for administrator rights, "Not supported yet", the
// save-a-voice name field, the re-apply offer after a driver update, About, Uninstall). Headless:
// what it needs from the system goes through FlowHost, so the window and the tests drive the same
// object, and nothing elevated ever runs from a test.
#include "app/ui/layout.h"

#include <string>
#include <string_view>
#include <vector>

namespace om::ui {

class UiModel;

// A capture mic as the menu shows it. Free also covers a mic whose own filters OpenMic chains.
enum class MicKind { Free, Ours, NotSupported };
struct MicRow {
    std::wstring guid, name;
    MicKind kind = MicKind::Free;
};

// The tray setting from the prefs file's text: on unless it says tray=0 (a missing file is "").
bool trayFromPrefs(std::string_view text);

// The line along the print while nothing comes through: what would make sound appear.
const wchar_t* notHearingText(MicKind);

// What the flow asks of the system. The window implements it with ShellExecuteEx, the registry
// and LiveScreen; the tests with a fake that records every call.
class FlowHost {
public:
    virtual ~FlowHost() = default;
    // Starts OpenMic.exe with args behind the administrator prompt and returns at once. False when
    // it did not start; cancelled is set when the person declined the prompt.
    virtual bool startElevated(const std::wstring& args, bool& cancelled) = 0;
    virtual std::vector<MicRow> listMics() = 0;
    virtual void selectMic(const MicRow&) = 0;
    // After an add: the APO's block may still carry a refusal from before (Ruling 120).
    virtual void clearChainFailed() = 0;
    // Start with Windows is offered only when OpenMic is installed (the Run value names the
    // installed exe, Ruling 112).
    virtual bool canStartWithWindows() = 0;
    // OpenMic is installed on this PC (its program and data folders exist); a downloaded copy
    // that never ran its installer is not.
    virtual bool isInstalled() = 0;
    virtual bool startsWithWindows() = 0;
    virtual bool setStartWithWindows(bool on) = 0;
    virtual bool trayOn() = 0;
    virtual void setTray(bool on) = 0;
    // Starts `OpenMic.exe --uninstall` (it asks for administrator rights itself) and closes the
    // window, so this process no longer holds the program folder.
    virtual bool startUninstall() = 0;
    virtual void quit() = 0;
    // This copy can update itself: it is the installed one, and its build carries the update key.
    virtual bool canUpdate() = 0;
    virtual bool updatesOn() = 0;
    virtual void setUpdates(bool on) = 0;
    // Downloads the version setUpdate named and starts it; updateDone reports how that ended.
    virtual void startUpdate() = 0;
};

// How an update ended while this window is still open (a good one closes it).
enum class UpdateEnd { NoDownload, NotOurs, NoDisk, Installer };

// What an --elevated install exit code means for the person, for an update.
std::wstring updateExitText(int exitCode);

enum class SheetKind { None, Install, AddMic, RemoveMic, NotSupported, Working, Problem, SaveVoice, Reapply, About, Uninstall, Update };

// A sheet as it is drawn: a title, paragraphs, an optional one-line field and up to two buttons
// (primary on the right, in the accent; secondary left of it). An empty label = no such button.
struct SheetView {
    SheetKind kind = SheetKind::None;
    std::wstring title;
    std::vector<std::wstring> body;
    bool field = false;
    std::wstring fieldText, fieldError;
    std::wstring primary, secondary;
    bool danger = false;  // the primary removes something
};

// One row of the mic or app menu.
struct MenuRow {
    std::wstring text;
    std::wstring trail;    // right-aligned note: "Not supported yet", "Add", "On"
    bool on = false;       // the dot: the selected mic, or a setting that is on
    bool dim = false;      // a mic OpenMic cannot run on
    bool ruleBefore = false;
};
enum class MenuKind { None, Mic, App };
struct MenuView {
    MenuKind kind = MenuKind::None;
    std::vector<MenuRow> rows;
    int hot = -1;
};

// Where the menu and sheet parts are on screen, set by the window each frame (measured text), so
// pointer input lands on what is drawn.
struct FlowMap {
    Rect menuPanel;
    std::vector<Rect> menuRows;
    Rect sheetPanel, primary, secondary, field;
};

class Flow {
public:
    explicit Flow(FlowHost& host, UiModel& model) : host_(host), model_(model) {}

    // The mics as Windows lists them now; keeps the selection by GUID.
    void refreshMics();
    const std::vector<MicRow>& mics() const { return mics_; }
    // Selects the first mic OpenMic is on, else the first listed; false when there is none.
    bool selectStartMic();
    const MicRow* selectedMic() const;

    void openMicMenu();
    void openAppMenu();
    void closeMenu();
    MenuView menu();
    // A menu row was chosen (pointer or keyboard).
    void chooseRow(int row);

    // Save as a new voice: a sheet with a name field.
    void askVoiceName();
    // The re-apply offer for mics whose OpenMic filter a driver or Windows update took away.
    void offerReapply(const std::vector<MicRow>& mics);

    SheetView sheet() const;
    bool sheetOpen() const { return sheet_ != SheetKind::None; }
    bool menuOpen() const { return menu_ != MenuKind::None; }
    bool modal() const { return sheetOpen() || menuOpen(); }
    void confirm();  // the primary button, or Enter
    void cancel();   // the secondary button, Esc, or a click outside
    void setFieldText(const std::wstring& text);  // UI Automation: the name field's whole text
    void typeChar(wchar_t c);  // the name field (WM_CHAR): printable characters and Backspace (L'\b')

    // An elevated add or remove is running; the window polls it and reports its exit code.
    bool waiting() const { return waiting_; }
    void elevatedDone(int exitCode);
    // A newer version is ready to fetch. Quiet: it only lights the title bar's button and a menu row.
    void setUpdate(std::wstring version, bool filterChanges);
    bool updateReady() const { return !update_.empty() && !updating_; }
    // The button or the menu row: straight to it, or a sheet first when calls will drop.
    void askUpdate();
    void updateDone(UpdateEnd, int exitCode = 0);

    // The window closed while an add ran: mics still queued (a re-apply) are dropped.
    void stopQueue() { queue_.clear(); }

    // Pointer and keys while modal(). The map is the drawn geometry.
    void setMap(const FlowMap& m) { map_ = m; }
    void pointerDown(float x, float y);
    void pointerMove(float x, float y);
    void key(int vk);
    // The sheet button under the pointer: 1 primary, 2 secondary, 0 none.
    int sheetHot() const { return sheetHot_; }

private:
    void startAdd(const MicRow&);
    void runNext();
    void problem(std::wstring title, std::wstring text);
    void appRow(const std::wstring& text);

    FlowHost& host_;
    UiModel& model_;
    std::vector<MicRow> mics_;
    std::wstring selected_;
    MenuKind menu_ = MenuKind::None;
    int hot_ = -1;
    SheetKind sheet_ = SheetKind::None;
    MicRow target_;                 // the mic a sheet or a running elevation is about
    std::vector<MicRow> reapply_;   // the re-apply offer, then its queue
    std::vector<MicRow> queue_;
    void beginUpdate();
    std::wstring update_;  // the version on offer
    bool updateDrops_ = false, updating_ = false;
    enum class Op { Add, Remove, Install };
    Op op_ = Op::Add;
    bool waiting_ = false;
    std::wstring problemTitle_, problemText_;
    std::wstring name_, nameError_;
    FlowMap map_;
    int sheetHot_ = 0;
};

}  // namespace om::ui
