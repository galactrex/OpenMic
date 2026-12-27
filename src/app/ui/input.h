#pragma once
// Pointer and keyboard input of the OpenMic window. A HitMap says where every control of the
// screen is (built from the same geometry the drawing code uses, so a click lands on what is
// drawn); Input turns presses, drags, wheel notches and keys into UiModel changes, and tells the
// window what it has to do itself (open the mic menu, ask for a voice name). Headless: the window
// and the tests drive the same object. Coordinates are client DIPs.
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "app/ui/model.h"
#include "app/ui/topbar.h"
#include "app/ui/voiceprint.h"
#include "dsp/params.h"

#include <array>
#include <string>
#include <vector>

namespace om::ui {

// Menu is the open voice menu's panel between its rows (a click there does nothing).
enum class Target { None, Mic, Voice, Auto, AbA, AbB, Power, MenuVoice, SaveVoice, Menu, Band, Stage, Print };

struct Hit {
    Target target = Target::None;
    int index = -1;  // the voice, band or stage; -1 otherwise
    bool operator==(const Hit&) const = default;
};
using Focus = Hit;

struct Point {
    float x = 0, y = 0;
};

struct HitMap {
    Rect mic, voice, autoPill, abA, abB, power;
    // The voice menu, while it is open: then it is the only target.
    bool menuOpen = false;
    Rect menuPanel, menuSave;
    std::vector<Rect> menuItems;
    std::array<Point, 8> handles{};
    std::array<bool, 8> handleOn{};
    std::array<Rect, kStageCount> stages{};
    Rect print;
};

// Distance from a handle's centre that still grabs it.
inline constexpr float kHandleGrabDip = 14.f;

// top and menu are the states the screen is drawn with (the A/B weights, "edited" and the texts
// move the boxes).
HitMap buildHitMap(Gfx&, const Layout&, const TopBarState& top, const VoiceMenuState& menu, const dsp::ChainParams&,
                   double fs);
Hit hitTest(const HitMap&, float x, float y);

enum class Action { None, OpenMicMenu, SaveVoice, Auto };
enum class Cursor { Arrow, Hand, Move, UpDown };

class Input {
public:
    // Pointer travel, in DIPs, for one step of a stage value.
    static constexpr float kStageDragDip = 6.f;

    explicit Input(UiModel& model) : model_(model) {}
    void setMap(const HitMap& map) { map_ = map; }
    const HitMap& map() const { return map_; }

    Action pointerDown(float x, float y, bool shift);
    Cursor pointerMove(float x, float y);
    void pointerUp(float x, float y);
    void pointerLeave();
    void doubleClick(float x, float y);
    void wheel(float x, float y, int notches, bool shift);
    // Virtual-key codes: Tab and Shift+Tab move the focus, Enter and Space press the focused
    // control, the arrows edit it, Delete or Backspace resets a band or stage. Enter, Space or Down
    // on Voice opens the voice menu; while it is open Up and Down move the lit row, Enter or Space
    // picks it, Esc or Tab closes it. Other keys are the window's.
    Action key(int vk, bool shift);
    // For UI Automation: open the voice menu on the selected voice, and pick one of its rows (a
    // voice's index, or voices().size() for "Save as a new voice").
    void openVoiceMenu();
    Action pickMenuRow(int row);

    // The voice menu. menuHot: the lit row, a voice's index or voices().size() for "Save as a new
    // voice"; -1 = none (opened by the pointer, which has not moved onto a row yet).
    bool menuOpen() const { return menuOpen_; }
    int menuHot() const { return menuHot_; }

    Hit hover() const { return hover_; }
    Hit pressed() const { return pressed_; }
    Focus focus() const { return focus_; }
    // A focus ring shows only after keyboard use (focus-visible), never after a click.
    bool focusVisible() const { return focusVisible_; }
    bool dragging() const { return dragging_; }

private:
    std::vector<Focus> tabOrder() const;
    Action press(const Hit&);
    void openMenu(int hot);
    void closeMenu();
    Action menuKey(int vk, bool shift);

    UiModel& model_;
    HitMap map_;
    Hit hover_, pressed_;
    Focus focus_;
    bool focusVisible_ = false;
    bool dragging_ = false;
    // The drag in progress: where it started, and what the dragged band or stage was then.
    Point dragFrom_{};
    float bandStartX_ = 0, bandStartY_ = 0, bandStartGain_ = 0;
    int stageStepsDone_ = 0;
    bool fine_ = false;
    bool menuOpen_ = false;
    int menuHot_ = -1;
};

}  // namespace om::ui
