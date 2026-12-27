#pragma once
// The app's side of the live link to the APO: one mic's shared block (src/common/shared_block.h).
// It sends the chain parameters and the momentary A/B, keeps the APO feeding the ring with a
// heartbeat, and turns the raw meter taps into what the screen shows (peak hold, smoothed RMS,
// 10 s of gain reduction per dynamics stage). UI thread only; nothing here blocks.
#include "common/shared_block.h"
#include "dsp/params.h"

#include <windows.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace om::ui {

// Display levels, dBFS; gain reductions dB (<= 0): gate, de-esser, compressor, limiter.
struct Meters {
    float inPeakDb, inRmsDb, outPeakDb, outRmsDb;
    std::array<float, 4> grDb;
};

// The last 10 s of gain reduction per dynamics stage, sampled at 12 Hz.
class GrHistory {
public:
    static constexpr size_t kPoints = 120;
    static constexpr double kRateHz = 12.0;
    size_t size() const { return count_; }
    // i = 0 is the oldest point, size() - 1 the newest. dB, <= 0.
    float at(size_t stage, size_t i) const { return points_[stage][(head_ + kPoints - count_ + i) % kPoints]; }
    void push(const std::array<float, 4>& grDb);
    void clear() { head_ = count_ = 0; }

private:
    std::array<std::array<float, kPoints>, 4> points_{};
    size_t head_ = 0, count_ = 0;  // head_: where the next point goes
};

// The level going in (RMS) and the peaks coming out over the last seconds: the loudest of every
// kStepSec, plus the step still filling. One point is one bar of the bottom row's pictures.
class LevelHistory {
public:
    static constexpr double kStepSec = 0.075;
    static constexpr size_t kPoints = 160;
    void add(float inRmsDb, float outPeakDb, double nowSec);
    void clear();
    // Finished points, then the one filling: size() is 0 before the first add.
    size_t size() const { return started_ ? count_ + 1 : 0; }
    float in(size_t i) const { return i < count_ ? points_[at(i)][0] : filling_[0]; }
    float out(size_t i) const { return i < count_ ? points_[at(i)][1] : filling_[1]; }
    float phase() const { return phase_; }  // how far the filling step has come, 0..1

private:
    size_t at(size_t i) const { return (head_ + kPoints - count_ + i) % kPoints; }
    std::array<std::array<float, 2>, kPoints> points_{};
    std::array<float, 2> filling_{};
    size_t head_ = 0, count_ = 0;
    double stepFrom_ = 0;
    float phase_ = 0;
    bool started_ = false;
};

class Link {
public:
    static constexpr float kFloorDb = -120.0f;    // what the chain reports for silence
    static constexpr double kPeakHoldSec = 1.5;
    static constexpr double kPeakFallDbPerSec = 20.0;
    static constexpr float kPeakReachDb = 0.5f;
    static constexpr double kRmsSmoothSec = 0.3;  // one-pole time constant
    static constexpr double kAliveSec = 1.0;      // ownerBeat unchanged this long: not hearing the mic
    static constexpr double kHeartbeatSec = 1.0;
    // How far a push in flight can reach past the ringWrite the reader loaded (Task 9 reader
    // contract): a frame is trusted only while the writer, even mid-push, cannot reach its slot.
    static constexpr uint64_t kMaxPushFrames = common::kRingPushFrames;

    Link() = default;
    ~Link() { close(); }
    Link(const Link&) = delete;
    Link& operator=(const Link&) = delete;

    // Opens the mic's block (the APO creates it while something captures from the mic). False
    // while it does not exist yet; call again later. On success a stuck parameter write left by a
    // killed app is cleared and the parameters given so far are written straight away.
    bool open(std::wstring_view endpointGuid);
    // The same for a mapping name (tests use Local\ names).
    bool openMapping(std::wstring_view mappingName);
    void close();
    bool isOpen() const { return block_ != nullptr; }

    // Kept and written now if open; a write that meets another writer is retried on tick().
    void pushParams(const dsp::ChainParams& p);
    void setAB(bool bypass);
    // Call once per frame. nowSec is a monotonic clock in seconds.
    void tick(double nowSec);

    const Meters& meters() const { return meters_; }
    const GrHistory& history() const { return history_; }
    const LevelHistory& levels() const { return levels_; }

    // Copies the mono post-chain frames from cursor on, at most maxFrames, and moves cursor past
    // them. A reader that fell more than the ring behind (or whose cursor is from another block)
    // gets the newest frames instead, and gap is set: never torn or skipped frames without saying
    // so. cursor = 0 starts at the oldest frame still trusted.
    size_t readRing(float* dst, size_t maxFrames, uint64_t& cursor, bool* gap = nullptr) const;

    bool apoAlive() const { return alive_; }
    bool chainFailed() const;
    // Ruling 103: after the app re-checks a mic it just added, it clears the flag; an APO that
    // still cannot chain the vendor filter raises it again.
    void clearChainFailed();
    uint32_t sampleRate() const { return sampleRate_; }

private:
    bool onOpened();
    bool readTaps(dsp::MeterTaps& out);
    void follow(const dsp::MeterTaps& taps, double dt, double nowSec);
    // Nobody hears the processed path, so its gain reduction is not shown (the taps keep
    // measuring it while bypassed or off).
    bool dry() const { return bypass_ || (haveParams_ && !params_.enabled); }

    HANDLE mapping_ = nullptr;
    common::SharedBlock* block_ = nullptr;

    dsp::ChainParams params_{};
    bool haveParams_ = false;
    bool pending_ = false;  // params_ not yet in the block
    bool bypass_ = false;

    Meters meters_{kFloorDb, kFloorDb, kFloorDb, kFloorDb, {0, 0, 0, 0}};
    GrHistory history_;
    LevelHistory levels_;
    std::array<float, 4> grSinceSample_{0, 0, 0, 0};  // deepest reduction since the last history point
    double lastTick_ = -1.0, nextSample_ = -1.0, lastHeartbeat_ = -1e9;
    std::array<double, 2> peakHoldUntil_{0, 0};  // in, out
    std::array<double, 2> rmsPower_{0, 0};       // smoothed mean square, linear
    uint64_t lastBeat_ = 0;
    double beatChangedAt_ = -1e9;
    bool alive_ = false;
    uint32_t sampleRate_ = 0;
};

}  // namespace om::ui
