#pragma once
// Draws what Flow (flow.h) shows over the live screen: the mic menu under the mic picker, the app
// menu under the rail's three-dot cap, and a sheet centred on the window over a dimmed screen.
// The menus are built like the voice menu (picker.html option 1): the same panel, rows, dot and
// layered shadow. Geometry and drawing share one function, so pointer input lands on what is drawn.
#include "app/ui/flow.h"
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "app/ui/topbar.h"

#include <string>
#include <vector>

namespace om::ui {

struct OverlayGeometry {
    FlowMap map;
    std::vector<float> menuRules;  // y of each 1 px rule between menu rows
    // The sheet's text, wrapped to its width: each line with its baseline.
    struct Line {
        std::wstring text;
        float baseline;
        float indent = 0;  // from the sheet's text edge (About's title sits after the Om)
    };
    std::vector<Line> title, body;
    float errorBaseline = 0;
};

OverlayGeometry overlayGeometry(Gfx&, const Layout&, const TopBarState& top, const MenuView&, const SheetView&);

// sheetHot: 1 = the primary button under the pointer, 2 = the secondary, 0 = none. caretOn: the
// name field's caret is in the visible half of its blink. nowSec moves the Working sheet's line.
void drawOverlay(Gfx&, const Layout&, const TopBarState& top, const MenuView&, const SheetView&, int sheetHot,
                 bool caretOn, double nowSec = 0.0);

}  // namespace om::ui
