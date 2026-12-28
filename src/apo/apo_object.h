#pragma once
// The OpenMic APO object. One class serves both CLSIDs. The LFX always runs the voice chain. The
// SFX runs it only while no LFX instance runs on the endpoint: on some endpoints Windows never
// loads the legacy LFX slot (seen on a mic whose driver fills the modern SFX and MFX slots), and
// there the SFX is the only place the chain can run; where the LFX runs too, the SFX passes audio
// through, so the chain runs once either way.
// The LFX tells the SFX it is running through SharedBlock::lfxSeen. When the slot held a vendor APO
// before OpenMic (the mic's .backup file says so), that APO runs first, inside this object
// (inner_apo.h); if it cannot, its slot is passthrough and chainFailed is raised.
//
// Realtime rules for APOProcess: no allocation, no lock, no I/O, no system call beyond
// GetTickCount64, and no COM call beyond the vendor APO's own APOProcess. Everything it touches is
// sized in LockForProcess; everything that loads a system DLL, creates a COM object or reads a
// file happens in Initialize or LockForProcess.
#include "apo/inner_apo.h"
#include "common/shared_block.h"
#include "dsp/chain.h"
#include "dsp/params.h"

#include <windows.h>

#include <audioenginebaseapo.h>
#include <baseaudioprocessingobject.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace om::apo {

// Live objects and factory locks; DllCanUnloadNow answers from these.
inline LONG g_objects = 0;
inline LONG g_serverLocks = 0;

enum class Role { Lfx, Sfx };

// The engine creates APOs aggregated (outer != null, riid IUnknown), so the object needs an
// IUnknown of its own that does not forward to the outer. Same vtable shape as IUnknown.
struct INonDelegatingUnknown {
    virtual HRESULT STDMETHODCALLTYPE NDQueryInterface(REFIID riid, void** ppv) = 0;
    virtual ULONG STDMETHODCALLTYPE NDAddRef() = 0;
    virtual ULONG STDMETHODCALLTYPE NDRelease() = 0;
};

class ApoObject final : public CBaseAudioProcessingObject, public IAudioSystemEffects, public INonDelegatingUnknown {
public:
    // Class factory body: CLASS_E_NOAGGREGATION when outer is set and riid is not IUnknown.
    static HRESULT create(Role role, IUnknown* outer, REFIID riid, void** ppv);

    // Delegating IUnknown: everything goes to the outer object (or to ourselves when not aggregated).
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override { return outer_->QueryInterface(riid, ppv); }
    STDMETHODIMP_(ULONG) AddRef() override { return outer_->AddRef(); }
    STDMETHODIMP_(ULONG) Release() override { return outer_->Release(); }

    HRESULT STDMETHODCALLTYPE NDQueryInterface(REFIID riid, void** ppv) override;
    ULONG STDMETHODCALLTYPE NDAddRef() override;
    ULONG STDMETHODCALLTYPE NDRelease() override;

    STDMETHODIMP Initialize(UINT32 cbDataSize, BYTE* pbyData) override;
    STDMETHODIMP IsInputFormatSupported(IAudioMediaType* pOutputFormat, IAudioMediaType* pRequestedInputFormat,
                                        IAudioMediaType** ppSupportedInputFormat) override;
    STDMETHODIMP IsOutputFormatSupported(IAudioMediaType* pInputFormat, IAudioMediaType* pRequestedOutputFormat,
                                         IAudioMediaType** ppSupportedOutputFormat) override;
    STDMETHODIMP LockForProcess(UINT32 u32NumInputConnections, APO_CONNECTION_DESCRIPTOR** ppInputConnections,
                                UINT32 u32NumOutputConnections, APO_CONNECTION_DESCRIPTOR** ppOutputConnections) override;
    STDMETHODIMP UnlockForProcess() override;
    STDMETHODIMP Reset() override;
    STDMETHODIMP GetLatency(HNSTIME* pTime) override;
    STDMETHODIMP_(void) APOProcess(UINT32 u32NumInputConnections, APO_CONNECTION_PROPERTY** ppInputConnections,
                                   UINT32 u32NumOutputConnections, APO_CONNECTION_PROPERTY** ppOutputConnections) override;

private:
    ApoObject(Role role, IUnknown* outer);
    ~ApoObject() override;

    HRESULT refuseFormats(IAudioMediaType* opposite, IAudioMediaType* requested, IAudioMediaType** supported) const;
    bool chainOriginal(const std::wstring& guid, BYTE* initData, UINT32 cb);
    void lockInner(UINT32 numIn, APO_CONNECTION_DESCRIPTOR** in, UINT32 numOut, APO_CONNECTION_DESCRIPTOR** out);
    void storeLatency();
    bool runsChain() const { return role_ == Role::Lfx || sfxChain_; }
    void releaseMapping() noexcept;
    void applyShared(const common::SharedBlock& b);
    void publish(common::SharedBlock& b, const float* out, UINT32 frames);
#ifdef _DEBUG
    void trace(const char* fmt, ...) const;
#endif

    const Role role_;
    IUnknown* outer_ = nullptr;
    LONG ref_ = 1;

    // Resolved in Initialize from the endpoint GUID; empty when there is none or it is malformed.
    std::wstring dataDir_, micFile_, mappingName_;

    // The vendor APO this slot held before OpenMic, run ahead of our own stage.
    InnerApo inner_;

    dsp::Chain chain_;
    bool chainReady_ = false;  // the chain is prepared for the locked format (an SFX may be wider)
    bool sfxChain_ = false;    // SFX only: no LFX runs, so this instance runs the chain
    double fs_ = 0.0;
    UINT32 channels_ = 0;
    UINT32 maxFrames_ = 0;
    std::vector<float> mono_;  // ring frames of the current block, sized in LockForProcess
    // GetLatency may come from any engine thread, so it reads this snapshot, never the chain.
    std::atomic<HNSTIME> latencyHns_{0};

    HANDLE mapping_ = nullptr;
    common::SharedBlock* block_ = nullptr;
    uint64_t token_ = 0;         // this instance's owner token, nonzero
    uint64_t appliedSeq_ = 0;    // paramSeq of the parameters last applied; 0 = none yet
    uint64_t seenBeat_ = 0;      // last ownerBeat seen while not the owner...
    ULONGLONG seenBeatAt_ = 0;   // ...and when it last moved
};

}  // namespace om::apo
