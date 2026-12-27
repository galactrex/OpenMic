#pragma once
// The headless UI model of the OpenMic window: what every click, drag, key and wheel notch does
// to the selected mic's settings. The window and the tests drive the same object. Changes go to
// the live link at most 60 times a second and to the mic's .omic file 500 ms after the last one;
// the momentary A/B goes to the link only and is never saved (D3).
#include "dsp/params.h"
#include "dsp/presets.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace om::ui {

struct PrintMap;

// Where the model sends live settings: the app's Link, or a test double.
class ParamSink {
public:
    virtual ~ParamSink() = default;
    virtual void pushParams(const dsp::ChainParams&) = 0;
    virtual void setAB(bool bypass) = 0;
};

// The chain row's stages, each with its big value: rumble cut Hz, gate threshold dB, de-esser
// frequency Hz, compressor ratio, limiter ceiling dBFS, output gain dB.
enum class Stage { RumbleCut, Gate, DeEsser, Compressor, Limiter, Output };

// A stage's value range (the limits dsp::clamp holds it to) and its arrow-key step.
struct StageRange {
    float min, max, step;
};
StageRange stageRange(Stage);

struct VoiceEntry {
    std::wstring name;
    dsp::ChainParams params;
    bool builtIn;
};

class UiModel {
public:
    static constexpr double kLinkIntervalSec = 1.0 / 60.0;
    static constexpr double kSaveDelaySec = 0.5;

    // dataDir: the folder holding mics\ and voices\ (sys::dataDir() in the app).
    UiModel(std::wstring dataDir, ParamSink& link);
    ~UiModel();
    UiModel(const UiModel&) = delete;
    UiModel& operator=(const UiModel&) = delete;

    // Saves what the previous mic still has pending, lets go of B, and loads this mic's
    // settings (Broadcast when it has none yet or they cannot be read).
    void selectMic(std::wstring_view endpointGuid);
    const std::wstring& mic() const { return mic_; }

    const std::vector<VoiceEntry>& voices() const { return voices_; }
    size_t selectedVoice() const { return voice_; }
    void clickPreset(dsp::Voice);
    void clickVoice(size_t index);
    // Stores the current settings as dataDir\voices\<name>.omic and selects it. False for a name
    // that is empty, too long, not a plain file name, or already a voice.
    bool saveAsNewVoice(std::wstring_view name);
    // The settings differ from the selected voice's (power aside: it is the saved on/off).
    bool edited() const;
    // The selected voice as it is, without the person's changes.
    const dsp::ChainParams& voiceParams() const { return voices_[voice_].params; }

    // Auto's settings on the selected voice; the power stays as it is. undoAuto brings back what
    // was there before the last applyAuto, once.
    void applyAuto(const dsp::ChainParams&);
    void undoAuto();
    // The settings are still as Auto left them (power aside).
    bool byAuto() const;

    // Bands. -1 = none selected.
    int selectedBand() const { return band_; }
    void selectBand(int band);
    void dragBand(int band, float freqHz, float gainDb);
    void dragBandTo(int band, float x, float y, const PrintMap&);
    void wheelBand(int band, int notches);     // Q: each notch x or / 1.1
    void resetBand(int band);                  // the selected voice's value (double-click)
    void nextBand(bool backwards);             // Tab / Shift+Tab over bands that are on
    void nudgeBand(int right, int up, bool fine);  // arrows: a semitone or 1/48 octave; 0.5 or 0.1 dB

    float stageValue(Stage) const;
    void setStageValue(Stage, float value);
    void stepStage(Stage, int steps, bool fine);  // wheel, arrows and vertical drag
    void resetStage(Stage);

    void toggleAB();
    bool abBypassed() const { return ab_; }
    void togglePower();

    const dsp::ChainParams& params() const { return params_; }

    // Call every frame. nowSec: a monotonic clock in seconds.
    void tick(double nowSec);
    // Writes a pending change now (window closing).
    void flush();
    // The Win32 error of the last failed save (0 after a good one). A failed save is retried
    // 500 ms later; the window shows this while it is not 0.
    unsigned long saveError() const { return saveError_; }

private:
    void changed();
    bool writeMicFile();
    void loadVoices();

    std::wstring dataDir_;
    ParamSink& link_;
    std::wstring mic_;
    std::vector<VoiceEntry> voices_;
    size_t voice_ = 0;
    dsp::ChainParams params_{};
    std::optional<dsp::ChainParams> auto_, beforeAuto_;
    int band_ = -1;
    bool ab_ = false;

    double now_ = 0.0, lastPush_ = -1e9, lastChange_ = 0.0;
    bool linkDirty_ = false, fileDirty_ = false;
    unsigned long saveError_ = 0;
};

}  // namespace om::ui
