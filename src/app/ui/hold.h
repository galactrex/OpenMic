#pragma once
// OpenMic's filter runs only while something records the mic, so with no call or recorder open the
// window had nothing to show. While the window shows a mic that has OpenMic, it records that mic
// itself (and throws the sound away) so the filter runs and the picture moves. Hidden or
// minimised, it lets go, and Windows' mic-in-use icon goes with it.
//
// It also says what is wrong when the picture still does not move: Windows would not open the
// mic, or the mic is open and the filter never answered.
#include "app/ui/flow.h"
#include "app/ui/strings.h"

#include <algorithm>
#include <string>

namespace om::ui {

class HoldHost {
public:
    virtual ~HoldHost() = default;
    virtual void open(const std::wstring& endpointGuid) = 0;
    virtual void close() = 0;
    // The recording could not start, or stopped (the mic went away, or Windows refused it).
    virtual bool failed() = 0;
};

enum class HoldSays { Nothing, Starting, MicBlocked, NoFilter };

class MicHold {
public:
    // A running filter answers within a few audio blocks of the mic opening; a slow PC gets plenty more.
    static constexpr double kNoFilterSec = 3.0;
    static constexpr double kRetrySec = 5.0;

    explicit MicHold(HoldHost& host) : host_(host) {}
    ~MicHold() { release(); }
    MicHold(const MicHold&) = delete;
    MicHold& operator=(const MicHold&) = delete;

    // ours: OpenMic is on this mic. hearing: its filter answered this frame.
    void tick(double nowSec, bool visible, const std::wstring& guid, bool ours, bool hearing) {
        now_ = nowSec;
        const bool want = visible && ours && !guid.empty();
        if (!want) return release();
        if (!holding_ || guid != held_) {
            release();
            begin(guid);
            blocked_ = false;
        }
        if (hearing) {
            heardAt_ = now_;
            blocked_ = false;
        }
        if (host_.failed()) blocked_ = true;
        if (blocked_ && host_.failed() && now_ - openedAt_ >= kRetrySec) {
            host_.close();
            begin(guid);
        }
    }

    bool holding() const { return holding_; }
    HoldSays says() const {
        if (!holding_) return HoldSays::Nothing;
        if (blocked_) return HoldSays::MicBlocked;
        if (heardAt_ >= now_) return HoldSays::Nothing;
        return now_ - std::max(openedAt_, heardAt_) < kNoFilterSec ? HoldSays::Starting : HoldSays::NoFilter;
    }
    // The filter should appear any moment: worth looking for it often.
    bool starting() const { return says() == HoldSays::Starting; }

private:
    void begin(const std::wstring& guid) {
        host_.open(guid);
        held_ = guid;
        holding_ = true;
        openedAt_ = now_;
    }
    void release() {
        if (!holding_) return;
        host_.close();
        holding_ = blocked_ = false;
        held_.clear();
        heardAt_ = -1e9;
    }

    HoldHost& host_;
    std::wstring held_;
    bool holding_ = false, blocked_ = false;
    double now_ = 0, openedAt_ = 0, heardAt_ = -1e9;
};

// The line under the picture while the filter is not heard.
inline const wchar_t* waitingText(MicKind kind, HoldSays says) {
    if (kind == MicKind::Ours && says == HoldSays::NoFilter) return str::kNoFilter;
    if (kind == MicKind::Ours && says == HoldSays::MicBlocked) return str::kMicBlocked;
    return notHearingText(kind);
}

}  // namespace om::ui
