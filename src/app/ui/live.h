#pragma once
// What the OpenMic window does each frame, without the window: it keeps the live link to the
// selected mic's APO open, ticks the UI model (which sends settings at most 60 times a second
// and saves them 500 ms after the last change), feeds the post-chain ring into the voiceprint
// analysis, and builds the ScreenState that drawScreen draws.
//
// While the window is hidden or minimised it neither writes the heartbeat nor reads the ring, so
// the APO stops filling the ring 5 s later (Task 11); only the model's pending save runs.
#include "app/ui/link.h"
#include "app/ui/model.h"
#include "app/ui/still.h"
#include "dsp/waterfall.h"

#include <string>
#include <string_view>
#include <vector>

namespace om::ui {

class LiveScreen {
public:
    // How often a closed link is tried again (the APO makes its block when a capture starts).
    static constexpr double kReopenSec = 1.0;
    static constexpr double kReopenSoonSec = 0.05;

    explicit LiveScreen(std::wstring dataDir);
    LiveScreen(const LiveScreen&) = delete;
    LiveScreen& operator=(const LiveScreen&) = delete;

    // mappingName: the block to open; empty = the APO's name for this endpoint.
    void selectMic(std::wstring_view endpointGuid, std::wstring_view displayName, std::wstring_view mappingName = {});
    // nowSec: a monotonic clock in seconds.
    void frame(double nowSec, bool visible);

    const ScreenState& screen() const { return screen_; }
    // The APO is running for this mic and its beat is fresh.
    bool hearing() const { return link_.isOpen() && link_.apoAlive(); }
    UiModel& model() { return model_; }
    Link& link() { return link_; }
    // A capture is about to start: look for the APO's block often, so it is found with it.
    void expectSoon(bool on) { soon_ = on; }

private:
    class Sink : public ParamSink {
    public:
        explicit Sink(Link& link) : link_(link) {}
        void pushParams(const dsp::ChainParams& p) override { link_.pushParams(p); }
        void setAB(bool bypass) override { link_.setAB(bypass); }

    private:
        Link& link_;
    };

    void tryOpen(double nowSec);
    void readRing();
    void build();

    Link link_;
    Sink sink_{link_};
    UiModel model_;
    dsp::WaterfallAnalyzer analyzer_;
    std::wstring micGuid_, micName_, mapping_;
    double nextOpen_ = 0.0;
    bool soon_ = false;
    uint64_t cursor_ = 0;
    uint32_t analyzerFs_ = 0;
    std::vector<float> ringBuf_;
    ScreenState screen_;
};

}  // namespace om::ui
