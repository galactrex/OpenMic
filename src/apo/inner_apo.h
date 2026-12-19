#pragma once
// The vendor APO that OpenMic replaced in the endpoint's LFX or SFX slot, hosted inside our APO
// and run first, so the vendor's processing is kept (spec section 6).
//
// Created the way the audio engine creates APOs (spike/FINDINGS.md: aggregated, riid IUnknown),
// under a small controlling object of our own rather than the engine's outer object, so the
// vendor's AddRef/Release never keep the engine's aggregate (and with it ours) alive.
//
// Failure containment: every step that can fail (create, Initialize, format negotiation, lock)
// leaves the slot as passthrough and reports failed(); the caller raises chainFailed and keeps
// running its own processing. process() runs the vendor under a structured-exception guard for
// hardware faults (access violation and the like) raised synchronously inside the vendor's
// APOProcess on this thread; after one, the vendor is never called again, not even to unlock or
// release it, because its state can no longer be trusted. Not guarded, because nothing in this
// process can guard them: a vendor that hangs, corrupts memory that fails later elsewhere, faults
// on its own threads, throws a C++ exception across the COM boundary, or ends the process with a
// fail-fast (/GS, __fastfail). The same vendor in its own slot would take audiodg down the same way.
#include <windows.h>

#include <audioenginebaseapo.h>

#include <atomic>
#include <vector>

namespace om::apo {

class InnerApo {
public:
    InnerApo() = default;
    ~InnerApo();
    InnerApo(const InnerApo&) = delete;
    InnerApo& operator=(const InnerApo&) = delete;

    // Non-RT (Initialize). CoCreateInstance(original), aggregated, then its Initialize with the
    // engine's init data: the same bytes and size (whichever APOInitSystemEffects layout), except
    // APOInit.clsid, which becomes original because audioenginebaseapo.idl defines it as the CLSID
    // of the APO being initialised and a mismatch as an error. Refuses OpenMic's own CLSIDs.
    // On failure nothing is kept and failed() is true.
    HRESULT create(REFCLSID original, BYTE* initData, UINT32 cb);

    // Non-RT (LockForProcess, after ours succeeded). The same descriptors the engine gave us: one
    // input, one output, same format. Asks the vendor about that format, sizes the buffer it
    // writes into, and locks it. On failure the slot is passthrough until the next lock and
    // failed() is true; a later lock the vendor accepts clears it. S_FALSE when there is no vendor.
    HRESULT lock(UINT32 numIn, APO_CONNECTION_DESCRIPTOR** in, UINT32 numOut, APO_CONNECTION_DESCRIPTOR** out);

    // Non-RT (Initialize). The slot names a class that must not be created (not a registered APO):
    // nothing is created, the slot is passthrough and failed() is true.
    void refuse() { failed_ = true; }

    // RT. Runs the vendor on in and describes its output in out: our own buffer when it ran,
    // otherwise *in itself (passthrough). Never allocates, locks or logs.
    void process(APO_CONNECTION_PROPERTY* in, APO_CONNECTION_PROPERTY* out);

    // Non-RT (UnlockForProcess, Reset): forwarded while the vendor is locked and has not faulted.
    void unlock();
    void reset();

    bool created() const { return rt_ != nullptr; }
    bool locked() const { return locked_; }
    // Create, Initialize, negotiation or lock failed, or the vendor faulted while processing.
    bool failed() const { return failed_ || faulted_.load(std::memory_order_relaxed); }
    // The vendor's own latency, read when it was locked; 0 when it is not.
    HNSTIME latency() const { return locked_ ? latencyHns_ : 0; }

private:
    void release();

    IUnknown* outer_ = nullptr;  // our controlling object; holds the vendor's non-delegating IUnknown
    IAudioProcessingObject* apo_ = nullptr;
    IAudioProcessingObjectRT* rt_ = nullptr;
    IAudioProcessingObjectConfiguration* cfg_ = nullptr;

    std::vector<float> buffer_;  // the vendor's output, sized in lock()
    UINT32 maxFrames_ = 0;
    UINT32 channels_ = 0;
    HNSTIME latencyHns_ = 0;
    bool locked_ = false;
    bool failed_ = false;
    // Set on the realtime thread, read by unlock/reset/the destructor on others.
    std::atomic<bool> faulted_{false};
};

}  // namespace om::apo
