#include "app/ui/link.h"

#include "sys/paths.h"
#include "sys/shared_map.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <string>

namespace om::ui {

namespace {

double toPower(float db) { return db <= Link::kFloorDb ? 0.0 : std::pow(10.0, db / 10.0); }
float toDb(double power) {
    return power <= 0.0 ? Link::kFloorDb : std::max(Link::kFloorDb, static_cast<float>(10.0 * std::log10(power)));
}

// Peak display: a new peak is taken at once and held; a level that keeps reaching it keeps the
// hold (block peaks of a steady sound wobble by a fraction of a dB). After the hold it falls at a
// fixed rate, never below the live peak.
float followPeak(float shown, float live, double& holdUntil, double dt, double now) {
    if (live >= shown - Link::kPeakReachDb) {
        holdUntil = now + Link::kPeakHoldSec;
        return std::max(shown, live);
    }
    if (now <= holdUntil) return shown;
    return std::max(live, static_cast<float>(shown - Link::kPeakFallDbPerSec * dt));
}

}  // namespace

void GrHistory::push(const std::array<float, 4>& grDb) {
    for (size_t s = 0; s < 4; ++s) points_[s][head_] = grDb[s];
    head_ = (head_ + 1) % kPoints;
    count_ = std::min(count_ + 1, kPoints);
}

void LevelHistory::add(float inRmsDb, float outPeakDb, double nowSec) {
    if (!started_) {
        started_ = true;
        stepFrom_ = nowSec;
        filling_ = {Link::kFloorDb, Link::kFloorDb};
    }
    // A long stall (window hidden) starts over: a stretched picture would be a lie about the past.
    if (nowSec - stepFrom_ > kStepSec * double(kPoints)) {
        clear();
        add(inRmsDb, outPeakDb, nowSec);
        return;
    }
    while (nowSec - stepFrom_ >= kStepSec) {
        points_[head_] = filling_;
        head_ = (head_ + 1) % kPoints;
        count_ = std::min(count_ + 1, kPoints);
        stepFrom_ += kStepSec;
        filling_ = {Link::kFloorDb, Link::kFloorDb};
    }
    filling_ = {std::max(filling_[0], inRmsDb), std::max(filling_[1], outPeakDb)};
    phase_ = std::clamp(float((nowSec - stepFrom_) / kStepSec), 0.f, 0.999f);
}

void LevelHistory::clear() {
    head_ = count_ = 0;
    phase_ = 0;
    started_ = false;
}

bool Link::open(std::wstring_view endpointGuid) {
    const std::wstring name = sys::mappingName(endpointGuid);
    if (name.empty()) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return false;
    }
    return openMapping(name);
}

bool Link::openMapping(std::wstring_view mappingName) {
    close();
    common::SharedBlock* view = nullptr;
    HANDLE h = sys::openMapping(mappingName, &view);
    if (!h) return false;
    mapping_ = h;
    block_ = view;
    return onOpened();
}

bool Link::onOpened() {
    // A previous app killed mid-write left paramSeq odd; the payload may be its half-copy, so the
    // current parameters go in straight after (Task 9).
    common::recoverIfStuck(*block_);
    if (haveParams_) pending_ = !common::writeParams(*block_, params_);
    block_->abBypass.store(bypass_ ? 1u : 0u, std::memory_order_relaxed);
    lastBeat_ = block_->ownerBeat.load(std::memory_order_relaxed);
    beatChangedAt_ = -1e9;
    alive_ = false;
    lastHeartbeat_ = -1e9;  // beat on the first tick
    history_.clear();
    levels_.clear();
    nextSample_ = -1.0;
    return true;
}

void Link::close() {
    sys::closeMapping(mapping_, block_);
    mapping_ = nullptr;
    block_ = nullptr;
    alive_ = false;
}

void Link::pushParams(const dsp::ChainParams& p) {
    params_ = p;
    haveParams_ = true;
    pending_ = !block_ || !common::writeParams(*block_, params_);
}

void Link::setAB(bool bypass) {
    bypass_ = bypass;
    if (block_) block_->abBypass.store(bypass ? 1u : 0u, std::memory_order_relaxed);
}

bool Link::readTaps(dsp::MeterTaps& out) {
    // Reader half of the meterSeq seqlock in ApoObject::publish. A few tries, never a wait: a
    // copy that overlapped a write is thrown away unread, and the last frame's values stay.
    for (int attempt = 0; attempt < 4; ++attempt) {
        const uint64_t before = block_->meterSeq.load(std::memory_order_acquire);
        if ((before & 1u) != 0) continue;
        dsp::MeterTaps copy;
        std::memcpy(&copy, &block_->taps, sizeof(copy));
        const uint32_t rate = block_->sampleRate;
        std::atomic_thread_fence(std::memory_order_acquire);
        if (block_->meterSeq.load(std::memory_order_relaxed) != before) continue;
        out = copy;
        sampleRate_ = rate;
        return true;
    }
    return false;
}

void Link::follow(const dsp::MeterTaps& t, double dt, double now) {
    meters_.inPeakDb = followPeak(meters_.inPeakDb, t.inPeakDb, peakHoldUntil_[0], dt, now);
    meters_.outPeakDb = followPeak(meters_.outPeakDb, t.outPeakDb, peakHoldUntil_[1], dt, now);
    // RMS is smoothed in power, so a voice rises on the meter the way it rises in the room.
    const double a = 1.0 - std::exp(-dt / kRmsSmoothSec);
    rmsPower_[0] += (toPower(t.inRmsDb) - rmsPower_[0]) * a;
    rmsPower_[1] += (toPower(t.outRmsDb) - rmsPower_[1]) * a;
    meters_.inRmsDb = toDb(rmsPower_[0]);
    meters_.outRmsDb = toDb(rmsPower_[1]);
    const bool isDry = dry();
    const std::array<float, 4> gr{t.gateGrDb, t.essGrDb, t.compGrDb, t.limGrDb};
    for (size_t s = 0; s < 4; ++s) {
        meters_.grDb[s] = isDry ? 0.0f : std::min(0.0f, gr[s]);
        grSinceSample_[s] = std::min(grSinceSample_[s], meters_.grDb[s]);
    }
}

void Link::tick(double nowSec) {
    const double dt = lastTick_ < 0.0 ? 0.0 : std::max(0.0, nowSec - lastTick_);
    lastTick_ = nowSec;
    if (!block_) return;

    if (nowSec - lastHeartbeat_ >= kHeartbeatSec) {
        // The APO compares this with its own GetTickCount64 (the ring stops 5 s after the last beat).
        block_->appHeartbeat.store(GetTickCount64(), std::memory_order_relaxed);
        lastHeartbeat_ = nowSec;
    }
    if (pending_) pending_ = !common::writeParams(*block_, params_);

    const uint64_t beat = block_->ownerBeat.load(std::memory_order_relaxed);
    if (beat != lastBeat_) {
        lastBeat_ = beat;
        beatChangedAt_ = nowSec;
    }
    alive_ = nowSec - beatChangedAt_ < kAliveSec;

    // A silent APO's last taps would freeze on screen: show silence instead.
    dsp::MeterTaps taps{kFloorDb, kFloorDb, kFloorDb, kFloorDb, 0, 0, 0, 0};
    if (alive_ && !readTaps(taps)) {
        taps = dsp::MeterTaps{meters_.inPeakDb, toDb(rmsPower_[0]), meters_.outPeakDb, toDb(rmsPower_[1]),
                              meters_.grDb[0],  meters_.grDb[1],    meters_.grDb[2],   meters_.grDb[3]};
    }
    follow(taps, dt, nowSec);
    levels_.add(taps.inRmsDb, taps.outPeakDb, nowSec);

    const double period = 1.0 / GrHistory::kRateHz;
    if (nextSample_ < 0.0) nextSample_ = nowSec + period;
    // A long stall (window hidden) adds one point, not a burst of copies.
    if (nowSec >= nextSample_) {
        history_.push(grSinceSample_);
        grSinceSample_ = {0, 0, 0, 0};
        nextSample_ += period;
        if (nextSample_ <= nowSec) nextSample_ = nowSec + period;
    }
}

size_t Link::readRing(float* dst, size_t maxFrames, uint64_t& cursor, bool* gap) const {
    if (gap) *gap = false;
    if (!block_ || maxFrames == 0) return 0;
    const common::SharedBlock& b = *block_;
    constexpr uint64_t kRing = common::kRingFrames;
    // Frames below this may be overwritten by a push in flight when `write` was read.
    auto oldestSafe = [](uint64_t write) { return write + kMaxPushFrames > kRing ? write + kMaxPushFrames - kRing : 0; };

    const uint64_t write = b.ringWrite.load(std::memory_order_acquire);
    uint64_t start = cursor;
    bool lost = false;
    if (start > write) {  // a cursor from another block, or one that restarted
        lost = true;
        start = write > maxFrames ? write - maxFrames : 0;
    }
    if (start < oldestSafe(write)) {
        lost = true;
        start = std::max(oldestSafe(write), write > maxFrames ? write - maxFrames : 0);
    }
    size_t n = static_cast<size_t>(std::min<uint64_t>(maxFrames, write - start));
    // Benign race, like the parameter seqlock: frames are copied while the writer may be
    // overwriting them, and any that it could have reached are dropped below, unread.
    for (size_t done = 0; done < n;) {
        const auto at = static_cast<size_t>((start + done) % kRing);
        const size_t run = std::min(n - done, static_cast<size_t>(kRing) - at);
        std::memcpy(dst + done, &b.ring[at], run * sizeof(float));
        done += run;
    }
    std::atomic_thread_fence(std::memory_order_acquire);
    const uint64_t after = b.ringWrite.load(std::memory_order_relaxed);
    const uint64_t safe = oldestSafe(after);
    if (start < safe) {
        const auto torn = static_cast<size_t>(std::min<uint64_t>(n, safe - start));
        std::memmove(dst, dst + torn, (n - torn) * sizeof(float));
        n -= torn;
        start += torn;
        lost = true;
    }
    if (gap) *gap = lost;
    cursor = start + n;
    return n;
}

bool Link::chainFailed() const { return block_ && block_->chainFailed.load(std::memory_order_relaxed) != 0; }

void Link::clearChainFailed() {
    if (block_) block_->chainFailed.store(0, std::memory_order_relaxed);
}

}  // namespace om::ui
