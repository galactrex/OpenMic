#pragma once
// Text styles of concept B. Every value is copied from the CSS rule (or canvas font string) named
// next to it in design/concepts/b-voiceprint.html, including values the rule inherits: the body
// sets 'FLAR' 0, 'VOLM' 0 and weight 400, and canvas text never sees font-variation-settings, so
// it renders at the font's defaults (FLAR 0, VOLM 0).
#include "app/ui/tokens.h"

#include <cstdint>

namespace om::ui {

enum class TextStyle {
    Word,          // .word                "OpenMic"
    Maker,         // .maker               "Galactrex" in the rail
    Mic,           // .mic b               the mic's name ("Mic" itself is Button)
    Edited,        // .voice small         "edited" after the voice's name
    StageTitle,    // .stage h3
    StageValue,    // .stage .v
    StageUnit,     // .stage .v small
    StageSub,      // .stage .sub
    Axis,          // canvas '400 12px'    frequency and dB labels, rumble label
    BandLabel,     // canvas '500 13px'    band names; kAccent on the active band
    BandReadout,   // canvas '400 12.5px'  active band readout
    MeterLabel,    // canvas '500 12px'    "In", "Out"
    Button,        // .mic, .voice ("Mic", "Voice") and the voice menu's rows: 15 px regular, mist
    AbOn,          // .ab b                the side being heard ("A"), pearl 560
    AbOff,         // .ab span             the other side and "Compare", dim
};
inline constexpr int kTextStyleCount = 15;

struct TextSpec {
    float size;        // DIPs
    float weight;      // wght axis
    float flar;        // FLAR axis
    float volm;        // VOLM axis
    float trackingEm;  // CSS letter-spacing in em, added after every character like Chrome does
    std::uint32_t color;
};

constexpr TextSpec textSpec(TextStyle s) {
    switch (s) {
        // .word { font-size: var(--t-lg); font-weight: 560; 'FLAR' 60, 'VOLM' 0; letter-spacing: -0.01em }
        case TextStyle::Word: return {kTlg, 560.f, 60.f, 0.f, -0.01f, kPearl};
        // .maker { color: var(--dim); font-size: var(--t-xs); font-weight: 500 }
        case TextStyle::Maker: return {kTxs, 500.f, 0.f, 0.f, 0.f, kDim};
        // .mic { font-size: var(--t-md) }  .mic b { color: var(--pearl); font-weight: 520 }
        case TextStyle::Mic: return {kTmd, 520.f, 0.f, 0.f, 0.f, kPearl};
        // .voice small { font-size: var(--t-sm); color: var(--accent) }, weight and axes from body
        case TextStyle::Edited: return {kTsm, 400.f, 0.f, 0.f, 0.f, kAccent};
        // .stage h3 { font-size: var(--t-md); font-weight: 500; color: var(--mist) }
        case TextStyle::StageTitle: return {kTmd, 500.f, 0.f, 0.f, 0.f, kMist};
        // .stage .v { font-size: var(--t-xl); font-weight: 300; 'FLAR' 60, 'VOLM' 0;
        //             font-variant-numeric: tabular-nums lining-nums; letter-spacing: -0.01em }
        // Figures are proportional, not tabular: the approved stills show proportional figures (a
        // Chrome render of the concept with tabular-nums switched off matches their chain row
        // exactly). The likely reason is that the Commissioner Google Fonts served the concept
        // carries no tnum feature, so Chrome could not apply tabular-nums. lining-nums is moot
        // (the font has no lnum; its default figures are lining). So no TextSpec carries figure
        // settings. Proportional figures change width as a value moves; the live screen holds
        // them in a fixed-width box instead (Task 23).
        case TextStyle::StageValue: return {kTxl, 300.f, 60.f, 0.f, -0.01f, kPearl};
        // .stage .v small { 'FLAR' 0, 'VOLM' 0; font-size: var(--t-sm); color: var(--mist); letter-spacing: 0 },
        // weight 300 and the numeric variants inherited from .v (proportional, as above)
        case TextStyle::StageUnit: return {kTsm, 300.f, 0.f, 0.f, 0.f, kMist};
        // .stage .sub { font-size: var(--t-sm); color: var(--dim); font-variant-numeric: tabular-nums },
        // proportional as approved (see StageValue)
        case TextStyle::StageSub: return {kTsm, 400.f, 0.f, 0.f, 0.f, kDim};
        // g.font = '400 12px Commissioner'; fillStyle '#7D89A9'
        case TextStyle::Axis: return {kTxs, 400.f, 0.f, 0.f, 0.f, kDim};
        // g.font = '500 13px Commissioner'; fillStyle '#A9B3CC' (active '#A9C9FF')
        case TextStyle::BandLabel: return {kTsm, 500.f, 0.f, 0.f, 0.f, kMist};
        // g.font = '400 12.5px Commissioner'; fillStyle '#EEF1F6'
        case TextStyle::BandReadout: return {12.5f, 400.f, 0.f, 0.f, 0.f, kPearl};
        // g.font = '500 12px Commissioner'; fillStyle '#A9B3CC'
        case TextStyle::MeterLabel: return {kTxs, 500.f, 0.f, 0.f, 0.f, kMist};
        // .mic, .voice { font-size: var(--t-md); color: var(--mist) }, .menu div { font-size: var(--t-md) }
        // (picker.html, option 1); weight and axes from body
        case TextStyle::Button: return {kTmd, 400.f, 0.f, 0.f, 0.f, kMist};
        // .ab { font-size: var(--t-md); color: var(--dim) }  .ab b { color: var(--pearl); font-weight: 560 }
        case TextStyle::AbOn: return {kTmd, 560.f, 0.f, 0.f, 0.f, kPearl};
        // .ab span: the .ab rule itself, body weight and axes
        case TextStyle::AbOff: return {kTmd, 400.f, 0.f, 0.f, 0.f, kDim};
    }
    return {kTmd, 400.f, 0.f, 0.f, 0.f, kPearl};
}

}  // namespace om::ui
