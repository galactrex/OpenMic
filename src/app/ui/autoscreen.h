#pragma once
// Draws Auto's screens (design/concepts/auto.html, look C) over the window's background, under
// the top row. Geometry and drawing share one function, so the pointer lands on what is drawn.
#include "app/ui/autoflow.h"
#include "app/ui/gfx.h"
#include "app/ui/layout.h"

#include <string>
#include <vector>

namespace om::ui {

struct AutoGeometry {
    AutoMap map;
    std::vector<std::wstring> lines;  // the sentence, or a refusal's title
    float firstBaseline = 0, leading = 0;
    std::vector<std::wstring> body;   // a refusal's text
    float bodyBaseline = 0;
    Rect wave[2];                     // Listening uses the first
    float sideBaseline = 0, lineBaseline = 0, footBaseline = 0;
};

AutoGeometry autoGeometry(Gfx&, const Layout&, const AutoView&);
void drawAuto(Gfx&, const Layout&, const AutoView&);
const wchar_t* autoLabel(AutoButton);

}  // namespace om::ui
