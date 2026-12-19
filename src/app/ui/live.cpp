#include "app/ui/live.h"

#include "sys/paths.h"

#include <algorithm>
#include <cstring>

namespace om::ui {

namespace {

// The most frames read from the ring in one frame: a whole ring (a window that comes back after
// a stall gets the newest ~0.7 s instead of everything it missed).
constexpr size_t kReadFrames = common::kRingFrames;

}  // namespace

LiveScreen::LiveScreen(std::wstring dataDir) : model_(std::move(dataDir), sink_) {
    ringBuf_.resize(kReadFrames);
    screen_.waterfall.frames = dsp::WaterfallAnalyzer::kRows;
    screen_.waterfall.bins = dsp::WaterfallAnalyzer::kBins;
    screen_.waterfall.db.assign(size_t(screen_.waterfall.frames) * screen_.waterfall.bins,
                                dsp::WaterfallAnalyzer::kFloorDb);
    analyzer_.prepare(48000.0);
    build();
}

void LiveScreen::selectMic(std::wstring_view endpointGuid, std::wstring_view displayName, std::wstring_view mappingName) {
    link_.close();
    micGuid_ = endpointGuid;
    micName_ = displayName;
    mapping_ = mappingName.empty() ? sys::mappingName(endpointGuid) : std::wstring(mappingName);
    model_.selectMic(endpointGuid);
    nextOpen_ = 0.0;
    cursor_ = 0;
    analyzerFs_ = 0;
    std::fill(screen_.waterfall.db.begin(), screen_.waterfall.db.end(), dsp::WaterfallAnalyzer::kFloorDb);
    ++screen_.waterfall.version;
    build();
}

void LiveScreen::tryOpen(double nowSec) {
    if (link_.isOpen() || mapping_.empty() || nowSec < nextOpen_) return;
    nextOpen_ = nowSec + kReopenSec;
    if (link_.openMapping(mapping_)) cursor_ = 0;
}

void LiveScreen::readRing() {
    if (!hearing()) return;
    const uint32_t fs = link_.sampleRate();
    if (fs == 0) return;
    if (fs != analyzerFs_) {
        analyzer_.prepare(double(fs));
        analyzerFs_ = fs;
    }
    for (;;) {
        const size_t n = link_.readRing(ringBuf_.data(), ringBuf_.size(), cursor_);
        if (n == 0) break;
        analyzer_.push(ringBuf_.data(), n);
        if (n < ringBuf_.size()) break;
    }
    if (analyzer_.rowReady()) {
        std::memcpy(screen_.waterfall.db.data(), analyzer_.rowsDb(), screen_.waterfall.db.size() * sizeof(float));
        ++screen_.waterfall.version;
    }
}

void LiveScreen::frame(double nowSec, bool visible) {
    model_.tick(nowSec);
    if (!visible) return;  // no heartbeat, no ring: the APO stops the ring after 5 s
    tryOpen(nowSec);
    link_.tick(nowSec);
    readRing();
    build();
}

void LiveScreen::build() {
    ScreenState& s = screen_;
    s.top.micName = micName_;
    s.top.bypassed = model_.abBypassed();
    s.top.powerOn = model_.params().enabled;
    s.menu.names.clear();
    for (const VoiceEntry& v : model_.voices()) s.menu.names.push_back(v.name);
    s.menu.selected = int(model_.selectedVoice());
    s.menu.edited = model_.edited();
    s.top.voiceName = s.menu.selected >= 0 && size_t(s.menu.selected) < s.menu.names.size()
                          ? s.menu.names[size_t(s.menu.selected)]
                          : std::wstring();
    s.top.edited = s.menu.edited;
    s.params = model_.params();
    s.activeBand = model_.selectedBand();
    const Meters& m = link_.meters();
    s.inRmsDb = m.inRmsDb;
    s.inPeakDb = m.inPeakDb;
    s.outRmsDb = m.outRmsDb;
    s.outPeakDb = m.outPeakDb;
    s.readout.deesserNowDb = m.grDb[1];
    s.readout.compressorNowDb = m.grDb[2];
    s.readout.limiterNowDb = m.grDb[3];
    s.readout.outPeakDb = m.outPeakDb;
    s.readout.hearing = hearing();
    // The traces draw reduction as positive dB, oldest first.
    const GrHistory& h = link_.history();
    for (size_t stage = 0; stage < 4; ++stage) {
        std::vector<float>& t = s.readout.traces[stage];
        t.resize(h.size());
        for (size_t i = 0; i < h.size(); ++i) t[i] = -h.at(stage, i);
    }
    s.fs = link_.sampleRate() ? double(link_.sampleRate()) : 48000.0;
}

}  // namespace om::ui
