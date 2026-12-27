#pragma once
// The whole concept B screen, drawn by one function, and an offscreen still of it: the app's
// first screen rendered without a window into a PNG through WIC. Used by the fidelity test, by
// the dev tool om_render_still.exe and (Task 16) by OpenMic.exe --render-still.
#include "app/ui/autoflow.h"
#include "app/ui/chainrow.h"
#include "app/ui/flow.h"
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "app/ui/topbar.h"
#include "app/ui/voiceprint.h"
#include "dsp/params.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace om::ui {

// Everything the first screen shows.
struct ScreenState {
    TopBarState top;
    VoiceMenuState menu;
    dsp::ChainParams params{};
    Waterfall waterfall;
    int activeBand = -1;
    float inRmsDb = -96, inPeakDb = -96, outRmsDb = -96, outPeakDb = -96;
    ChainReadout readout;
    double fs = 48000.0;
    int hoverBand = -1, hotStage = -1;
    AutoMap autoMap;
    AutoView autoView;  // while it is open it takes the place of everything under the top row
};

class TitleBar;

// What the live window adds to a still: its title bar (hover and pressed caps, the maximised
// glyph) and the voiceprint cache.
struct ScreenExtras {
    const TitleBar* rail = nullptr;
    bool maximized = false;
    VoiceprintCache* cache = nullptr;
};

// Draws the full window in the device context's current target: background gradient, title
// rail, top row, voiceprint, meters and chain, then the voice menu when it is open. Call between
// BeginDraw and present().
void drawScreen(Gfx&, const Layout&, const ScreenState&, const ScreenExtras& extras = {});

// While no audio comes from the mic's OpenMic filter: a line along the print's bottom edge, where
// new sound enters, broken by a capsule glyph and the one thing to do.
void drawNotHearing(Gfx&, const Layout&, const wchar_t* message);

// Power off (the saved on/off): the curve, its handles and the chain step back behind a veil of
// the background ink, so the screen reads as off at a glance; the top row stays lit.
void drawPowerOffVeil(Gfx&, const Layout&);

// Loads a fixture directory written by tools/fixtures/export-voiceprint.mjs (values.json and the
// spectrogram it names) into a screen state, with the settings of the named preset.
bool loadFixture(const std::wstring& dir, ScreenState& out, std::wstring& error);

struct StillOptions {
    float widthDip = 1920.f;
    float heightDip = 934.f;
    float scale = 1.f;          // device pixel ratio; the PNG is round(width * scale) pixels wide
    std::wstring fixtureDir;    // see loadFixture
    bool forceWarp = false;     // draw with the WARP software rasteriser instead of the GPU
    // A menu or sheet drawn over the screen (overlay.h), for the state stills of the review.
    MenuView menu;
    SheetView sheet;
    int sheetHot = 0;
    bool caret = false;
    bool updateButton = false, updateHot = false;  // the title bar's Update button
    // Changes the fixture's screen before drawing (silence, B, power off ...), for the state stills.
    std::function<void(ScreenState&)> adjust;
    const wchar_t* notHearing = nullptr;  // the waiting line's text; null = the default
};

// 8-bit RGB pixels, top-down rows, no padding.
struct Image {
    unsigned width = 0, height = 0;
    std::vector<std::uint8_t> rgb;
    bool warp = false;  // set by renderStill: drawn by WARP (software), not a hardware device
};

// Renders the screen offscreen, text grayscale antialiased (see Gfx). False (and error set when
// given) on a bad fixture or any device, drawing or WIC failure.
bool renderStill(const StillOptions&, Image& out, std::wstring* error = nullptr);
bool renderStill(const StillOptions&, const std::wstring& outPng, std::wstring* error = nullptr);

bool readPng(const std::wstring& path, Image& out, std::wstring* error = nullptr);
bool writePng(const std::wstring& path, const Image& image, std::wstring* error = nullptr);

}  // namespace om::ui
