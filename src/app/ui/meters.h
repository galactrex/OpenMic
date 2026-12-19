#pragma once
// The In and Out level meters of concept B (drawMeter() in design/concepts/b-voiceprint.html):
// a rounded track, the RMS fill on a cobalt-to-ice gradient and a pearl peak tick, over -48..0 dB.
#include "app/ui/gfx.h"
#include "app/ui/layout.h"

#include <string_view>

namespace om::ui {

// rect is the meter's canvas; levels in dBFS.
void drawMeter(Gfx&, const Rect& rect, std::wstring_view label, float rmsDb, float peakDb);

}  // namespace om::ui
