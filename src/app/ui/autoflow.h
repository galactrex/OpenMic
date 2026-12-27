#pragma once
// The Auto button's screens, headless: read a sentence out loud, then hear before and after and
// keep it, save it or undo it. While it listens the mic is raw (B), and the side that was heard
// comes back whichever way it ends. What it needs from the system goes through AutoHost.
#include "app/tune/listen.h"
#include "app/ui/layout.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace om::ui {

class UiModel;

class AutoHost {
public:
    virtual ~AutoHost() = default;
    // The selected mic, recorded by this app. readMic appends what came in since the last call,
    // interleaved, and sets the format once it is known; false = the mic is gone or never opened.
    virtual void openMic() = 0;
    virtual void closeMic() = 0;
    virtual bool readMic(std::vector<float>& out, double& fs, int& channels) = 0;
    // OpenMic's filter has taken the switch to B, or there is none on this mic.
    virtual bool micIsRaw() = 0;
    // tune::makeTake on another thread.
    virtual void work(std::vector<float> mono, double fs, dsp::ChainParams style) = 0;
    virtual std::optional<tune::Take> worked() = 0;
    // Plays from a sample on; playedTo is the sample being heard, or -1 once it has ended.
    virtual void play(std::shared_ptr<const std::vector<float>> clip, double fs, size_t from) = 0;
    virtual void stopPlaying() = 0;
    virtual long long playedTo() = 0;
    virtual void askVoiceName() = 0;
};

enum class AutoStage { Off, Listening, Working, Result, Refused };
enum class AutoButton { None, Stop, PlayBefore, PlayAfter, Undo, Save, Keep, Close, Again };

// What is drawn (autoscreen.h).
struct AutoView {
    AutoStage stage = AutoStage::Off;
    float read = 0;                      // Listening: 0..1 through the sentence
    std::vector<float> live;             // Listening: peaks so far, oldest first
    float liveGain = 3;
    std::vector<float> before, after;    // Result: peaks
    std::wstring beforeLine, afterLine, note;
    AutoButton playing = AutoButton::None;  // PlayBefore, PlayAfter or None
    AutoButton headOn = AutoButton::PlayAfter;  // the side the playhead is on
    float head = 0;                      // 0..1; 0 = at the start, not drawn
    std::wstring title, body;            // Refused
    AutoButton hot = AutoButton::None, focus = AutoButton::None;
    bool focusVisible = false;
};

struct AutoMap {
    // Indexed by AutoButton; a button that is not shown has no width.
    std::array<Rect, 9> buttons{};
    const Rect& operator[](AutoButton b) const { return buttons[size_t(b)]; }
    Rect& operator[](AutoButton b) { return buttons[size_t(b)]; }
};

// The line under each clip: what was wrong, and what changed.
std::wstring beforeText(const tune::Result&, const dsp::ChainParams& style);
std::wstring afterText(const tune::Result&, const dsp::ChainParams& style);

class AutoFlow {
public:
    static constexpr size_t kBars = 150;
    static constexpr double kRawSettleSec = 0.15, kRawWaitSec = 2.5, kMicWaitSec = 5.0;

    AutoFlow(AutoHost& host, UiModel& model) : host_(host), model_(model) {}

    bool open() const { return stage_ != AutoStage::Off; }
    AutoStage stage() const { return stage_; }
    void start(double nowSec);
    void tick(double nowSec, bool visible);
    // The window is closing or hiding: listening is given up, a result on screen stays.
    void leave();

    void setMap(const AutoMap& m) { map_ = m; }
    bool pointerMove(float x, float y);  // true over a button
    void pointerDown(float x, float y);
    void key(int vk, bool shift);
    void press(AutoButton);
    std::vector<AutoButton> buttons() const;  // the ones shown, in Tab order
    AutoButton focus() const { return focus_; }
    AutoView view() const;

private:
    void go(AutoStage, AutoButton focus);
    void finish();
    void refuse(tune::Verdict);
    void refuseMic();
    void unRaw();
    void pause();
    void play(AutoButton side);
    void end();

    AutoHost& host_;
    UiModel& model_;
    AutoStage stage_ = AutoStage::Off;
    double now_ = 0, startedAt_ = 0, rawSince_ = -1, lastTick_ = 0;
    std::wstring mic_;  // the one Auto was started for
    bool wasRaw_ = false, madeRaw_ = false, saving_ = false;
    tune::Listener ears_;
    std::vector<float> in_;
    float gain_ = 3;
    dsp::ChainParams style_;
    double fs_ = 0;
    std::shared_ptr<const std::vector<float>> before_, after_;
    std::vector<float> beforePeaks_, afterPeaks_;
    std::wstring beforeLine_, afterLine_, note_, title_, body_;
    AutoButton playing_ = AutoButton::None, headOn_ = AutoButton::PlayAfter;
    size_t at_ = 0;
    AutoMap map_;
    AutoButton hot_ = AutoButton::None, focus_ = AutoButton::None;
    bool focusVisible_ = false;
};

}  // namespace om::ui
