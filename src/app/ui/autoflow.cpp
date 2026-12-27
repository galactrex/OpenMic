#include "app/ui/autoflow.h"

#include "app/ui/model.h"
#include "app/ui/strings.h"
#include "dsp/eq.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cwctype>

namespace om::ui {

using tune::Verdict;

namespace {

// How far Auto moved the EQ around a frequency from the voice it started from.
double moved(const tune::Result& r, const dsp::ChainParams& style, double hz) {
    return dsp::EqStage::curveDb(r.params, hz, 48000.0) - dsp::EqStage::curveDb(style, hz, 48000.0);
}
constexpr double kMudHz = 250.0, kClearHz = 3200.0, kSharpHz = 7000.0, kHeardDb = 2.0;

}  // namespace

std::wstring beforeText(const tune::Result& r, const dsp::ChainParams& style) {
    const wchar_t* tone = moved(r, style, kMudHz) <= -kHeardDb     ? str::kAutoMuddy
                          : moved(r, style, kClearHz) >= kHeardDb  ? str::kAutoDull
                          : moved(r, style, kSharpHz) <= -kHeardDb ? str::kAutoSharp
                                                                   : nullptr;
    const int off = int(std::lround(tune::kTargetLoudness - r.loudnessBefore));
    const wchar_t* level = off >= 2 ? str::kAutoLow : off <= -2 ? str::kAutoLoud : nullptr;
    const std::wstring n = std::to_wstring(std::abs(off));
    if (tone && level) return std::wstring(tone) + L" and " + str::fill(level, L"{n}", n) + L".";
    if (tone) return std::wstring(tone) + str::kAutoLevelFine;
    if (level) return str::fill(level, L"{n}", n) + str::kAutoToneFine;
    return str::kAutoWasFine;
}

std::wstring afterText(const tune::Result& r, const dsp::ChainParams& style) {
    std::vector<std::wstring> parts;
    if (moved(r, style, kMudHz) <= -kHeardDb || moved(r, style, kClearHz) >= kHeardDb)
        parts.push_back(str::kAutoClearer);
    if (moved(r, style, kSharpHz) <= -kHeardDb) parts.push_back(str::kAutoSofter);
    if (r.loudnessAfter - r.loudnessBefore >= kHeardDb) parts.push_back(str::kAutoLouder);
    if (parts.empty()) return str::kAutoEven;
    // The gate has something to take away only where a room can be heard.
    if (r.noiseDb > -75.f && r.params.gateRangeDb < -3.f) parts.push_back(str::kAutoLessRoom);
    std::wstring out = parts[0];
    for (size_t i = 1; i < parts.size(); ++i)
        out += (i + 1 < parts.size() ? L", " : parts.size() > 2 ? L", and " : L" and ") + parts[i];
    out[0] = wchar_t(std::towupper(out[0]));
    return out + L".";
}

void AutoFlow::go(AutoStage stage, AutoButton focus) {
    stage_ = stage;
    focus_ = focus;
    hot_ = AutoButton::None;
    map_ = {};
}

void AutoFlow::start(double nowSec) {
    if (stage_ == AutoStage::Listening || stage_ == AutoStage::Working) return;
    pause();
    now_ = lastTick_ = startedAt_ = nowSec;
    rawSince_ = -1;
    saving_ = false;
    ears_ = {};
    gain_ = 3;
    // Fitted to the voice as it is, never on top of an earlier Auto.
    style_ = model_.voiceParams();
    mic_ = model_.mic();
    wasRaw_ = model_.abBypassed();
    if (!wasRaw_) model_.toggleAB();
    madeRaw_ = true;
    host_.openMic();
    go(AutoStage::Listening, AutoButton::Stop);
}

void AutoFlow::unRaw() {
    if (!madeRaw_) return;
    madeRaw_ = false;
    host_.closeMic();
    if (model_.abBypassed() != wasRaw_) model_.toggleAB();
}

void AutoFlow::finish() {
    unRaw();
    host_.work(ears_.voice(), ears_.fs(), style_);
    go(AutoStage::Working, AutoButton::None);
}

void AutoFlow::refuse(Verdict v) {
    unRaw();
    title_ = v == Verdict::Clipping ? str::kAutoClipTitle : v == Verdict::TooQuiet ? str::kAutoLowTitle : str::kAutoNoVoiceTitle;
    body_ = v == Verdict::Clipping ? str::kAutoClipBody : v == Verdict::TooQuiet ? str::kAutoLowBody : str::kAutoNoVoiceBody;
    go(AutoStage::Refused, AutoButton::Again);
}

void AutoFlow::refuseMic() {
    unRaw();
    title_ = str::kAutoNoMicTitle;
    body_ = str::kAutoNoMicBody;
    go(AutoStage::Refused, AutoButton::Again);
}

void AutoFlow::end() {
    unRaw();
    pause();
    at_ = 0;
    ears_ = {};
    before_ = after_ = nullptr;
    go(AutoStage::Off, AutoButton::None);
}

void AutoFlow::leave() {
    if (open()) end();
}

void AutoFlow::tick(double nowSec, bool visible) {
    now_ = nowSec;
    if (open() && model_.mic() != mic_) {
        wasRaw_ = false;  // the other mic starts on A
        return end();
    }
    switch (stage_) {
    case AutoStage::Listening: {
        if (!visible) return end();
        in_.clear();
        double fs = 0;
        int channels = 0;
        if (!host_.readMic(in_, fs, channels)) return refuseMic();
        if (!ears_.started()) {
            if (now_ - startedAt_ > kMicWaitSec && in_.empty()) return refuseMic();
            // What came before the filter let go is not the raw mic.
            if (rawSince_ < 0 && host_.micIsRaw()) rawSince_ = now_;
            const bool raw = (rawSince_ >= 0 && now_ - rawSince_ >= kRawSettleSec) || now_ - startedAt_ >= kRawWaitSec;
            if (raw && fs > 0) ears_.start(fs, channels);
            break;
        }
        ears_.push(in_);
        // A soft mic is drawn taller, eased so the picture does not jump.
        const float top = ears_.bars().empty() ? 0.f : *std::max_element(ears_.bars().begin(), ears_.bars().end());
        const float want = std::clamp(0.9f / std::max(top, 1e-3f), 1.f, 12.f);
        gain_ += (want - gain_) * std::clamp(float(now_ - lastTick_) * 6.f, 0.f, 1.f);
        if (ears_.state() != tune::Listener::State::Listening) finish();
        break;
    }
    case AutoStage::Working:
        if (std::optional<tune::Take> t = host_.worked()) {
            if (!tune::tuned(t->result.verdict)) return refuse(t->result.verdict);
            model_.applyAuto(t->result.params);
            fs_ = t->fs;
            beforePeaks_ = tune::peaks(t->before, kBars);
            afterPeaks_ = tune::peaks(t->after, kBars);
            before_ = std::make_shared<const std::vector<float>>(std::move(t->before));
            after_ = std::make_shared<const std::vector<float>>(std::move(t->after));
            beforeLine_ = beforeText(t->result, style_);
            afterLine_ = afterText(t->result, style_);
            note_ = t->result.verdict == Verdict::Noisy   ? str::kAutoNoisyNote
                    : t->result.verdict == Verdict::Quiet ? str::kAutoQuietNote
                                                          : L"";
            at_ = 0;
            headOn_ = AutoButton::PlayAfter;
            go(AutoStage::Result, AutoButton::PlayAfter);
        }
        break;
    case AutoStage::Result:
        if (playing_ != AutoButton::None) {
            const long long to = host_.playedTo();
            if (to < 0) {
                playing_ = AutoButton::None;
                at_ = 0;
            } else {
                at_ = size_t(to);
            }
        }
        // Saved: the settings are a voice of their own now.
        if (saving_ && !model_.byAuto()) end();
        break;
    default: break;
    }
    lastTick_ = now_;
}

void AutoFlow::pause() {
    if (playing_ == AutoButton::None) return;
    playing_ = AutoButton::None;
    host_.stopPlaying();
}

void AutoFlow::play(AutoButton side) {
    if (playing_ == side) return pause();
    const auto& clip = side == AutoButton::PlayBefore ? before_ : after_;
    if (!clip || clip->empty()) return;
    if (at_ >= clip->size()) at_ = 0;
    playing_ = headOn_ = side;
    host_.play(clip, fs_, at_);
}

void AutoFlow::press(AutoButton b) {
    const std::vector<AutoButton> shown = buttons();
    if (std::find(shown.begin(), shown.end(), b) == shown.end()) return;
    switch (b) {
    case AutoButton::Stop:
        if (ears_.talking() >= tune::kMinSpeechSec)
            finish();
        else
            end();
        break;
    case AutoButton::PlayBefore:
    case AutoButton::PlayAfter: play(b); break;
    case AutoButton::Undo:
        model_.undoAuto();
        end();
        break;
    case AutoButton::Save:
        pause();
        saving_ = true;
        host_.askVoiceName();
        break;
    case AutoButton::Keep:
    case AutoButton::Close: end(); break;
    case AutoButton::Again: start(now_); break;
    case AutoButton::None: break;
    }
}

std::vector<AutoButton> AutoFlow::buttons() const {
    switch (stage_) {
    case AutoStage::Listening: return {AutoButton::Stop};
    case AutoStage::Result:
        return {AutoButton::PlayBefore, AutoButton::PlayAfter, AutoButton::Undo, AutoButton::Save, AutoButton::Keep};
    case AutoStage::Refused: return {AutoButton::Close, AutoButton::Again};
    default: return {};
    }
}

bool AutoFlow::pointerMove(float x, float y) {
    hot_ = AutoButton::None;
    for (const AutoButton b : buttons()) {
        const Rect& r = map_[b];
        if (r.w > 0 && x >= r.x && x < r.right() && y >= r.y && y < r.bottom()) hot_ = b;
    }
    return hot_ != AutoButton::None;
}

void AutoFlow::pointerDown(float x, float y) {
    focusVisible_ = false;
    if (!pointerMove(x, y)) return;
    focus_ = hot_;
    press(hot_);
}

void AutoFlow::key(int vk, bool shift) {
    if (vk == VK_ESCAPE) return stage_ == AutoStage::Result ? press(AutoButton::Undo) : end();
    const std::vector<AutoButton> all = buttons();
    if (all.empty()) return;
    const auto at = std::find(all.begin(), all.end(), focus_);
    const int n = int(all.size()), i = at == all.end() ? -1 : int(at - all.begin());
    if (vk == VK_TAB) {
        focus_ = all[size_t(i < 0 ? 0 : (i + (shift ? n - 1 : 1)) % n)];
        focusVisible_ = true;
    } else if ((vk == VK_RETURN || vk == VK_SPACE) && i >= 0) {
        focusVisible_ = true;
        press(focus_);
    }
}

AutoView AutoFlow::view() const {
    AutoView v;
    v.stage = stage_;
    v.read = stage_ == AutoStage::Working ? 1.f : ears_.progress();
    // Longer than the picture is wide: it moves along.
    const std::vector<float>& bars = ears_.bars();
    v.live.assign(bars.end() - std::ptrdiff_t(std::min(bars.size(), kBars)), bars.end());
    v.liveGain = gain_;
    v.before = beforePeaks_;
    v.after = afterPeaks_;
    v.beforeLine = beforeLine_;
    v.afterLine = afterLine_;
    v.note = note_;
    v.playing = playing_;
    v.headOn = headOn_;
    v.head = after_ && !after_->empty() ? std::min(1.f, float(double(at_) / double(after_->size()))) : 0.f;
    v.title = title_;
    v.body = body_;
    v.hot = hot_;
    v.focus = focus_;
    v.focusVisible = focusVisible_;
    return v;
}

}  // namespace om::ui
