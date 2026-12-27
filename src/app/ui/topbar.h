#pragma once
// The row under the title rail in concept B (Om mark and wordmark, mic picker, voice picker, A/B
// Auto, A/B compare, power knob) and the voice menu that drops from the voice picker (picker.html, option 1).
#include "app/ui/gfx.h"
#include "app/ui/layout.h"

#include <string>
#include <vector>

namespace om::ui {

// The top-row control under the pointer (or pressed): drawn one step brighter.
enum class TopHot { None, Mic, Voice, Auto, A, B, Power };

struct TopBarState {
    std::wstring micName;
    bool bypassed = false;  // B (the dry signal) is being heard: B lit and underlined, A dim
    bool powerOn = true;
    TopHot hot = TopHot::None;
    std::wstring voiceName;  // the selected voice
    bool edited = false;     // "edited" after it: the settings differ from the voice's
    bool byAuto = false;     // ... and are as Auto set them: "auto" instead of "edited"
    // While Auto listens or shows its result only the brand, the mic and the voice stay.
    bool namesOnly = false;
};

// Where the top row's parts go, in DIPs: drawing and hit-testing both use this, so a click lands
// on what is drawn. Each box is the part's text (or knob) box, at least kMinTargetDip tall and
// centred on the row.
struct TopBarGeometry {
    std::wstring micName, voiceName;  // as drawn: cut with an ellipsis when the row is too narrow
    float markX = 0, markY = 0, wordX = 0;
    float byX = 0;  // "by Galactrex", on the wordmark's baseline
    float dividerX = 0;  // the 1 px rule between the brand and the mic picker
    float micLabelX = 0, micNameX = 0, chevronX = 0;
    float voiceDividerX = 0;  // the rule between the mic and the voice pickers
    float voiceLabelX = 0, voiceNameX = 0, voiceEditedX = 0, voiceChevronX = 0;
    float abX = 0, bX = 0, compareX = 0;  // "A", "B", "Compare" left edges
    float wA = 0, wB = 0;
    float knobX = 0;
    float baseline15 = 0, baseline13 = 0, wordBaseline = 0;
    Rect mic;    // "Mic", the name and the chevron
    Rect voice;  // "Voice", the name, "edited" and the chevron
    Rect autoPill;
    Rect abA, abB;
    Rect power;  // the knob
};
inline constexpr float kMinTargetDip = 24.f;
TopBarGeometry topBarGeometry(Gfx&, const Layout&, const TopBarState&);
void drawTopBar(Gfx&, const Layout&, const TopBarState&);

// The voice menu: every voice, a rule, then "Save as a new voice". Drawn over everything else.
struct VoiceMenuState {
    bool open = false;
    std::vector<std::wstring> names;
    int selected = -1;    // the dot and pearl text; -1 = none
    bool edited = false;  // "edited" at the right end of the selected row
    bool byAuto = false;  // "auto" there instead
    int hot = -1;         // the lit row: a voice, names.size() for Save, -1 = none
};

struct VoiceMenuGeometry {
    Rect panel;
    std::vector<Rect> items;  // one 40 DIP row per voice
    float ruleY = 0;          // the 1 px rule above Save
    Rect save;
};
inline constexpr float kMenuMinWidthDip = 260.f;
inline constexpr float kMenuRowDip = 40.f;
// The panel hangs under the voice picker, its left edge on the "Voice" label.
VoiceMenuGeometry voiceMenuGeometry(Gfx&, const Layout&, const TopBarGeometry&, const VoiceMenuState&);
void drawVoiceMenu(Gfx&, const Layout&, const TopBarState&, const VoiceMenuState&);

}  // namespace om::ui
