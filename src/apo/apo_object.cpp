// mmdeviceapi.h must come before anything that includes it without INITGUID (apo_object.h does,
// through the APO headers), or PKEY_AudioEndpoint_GUID is only declared and nothing defines it.
#include <windows.h>

#include <initguid.h>
#include <mmdeviceapi.h>

#include "apo/apo_object.h"

#include <audioengineextensionapo.h>
#include <ksmedia.h>
#include <propidl.h>

#include "common/backup_file.h"
#include "common/ids.h"
#include "common/settings_file.h"
#include "sys/data_file.h"
#include "sys/paths.h"
#include "sys/shared_map.h"

#include <pmmintrin.h>
#include <xmmintrin.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <optional>
#include <string>

#ifdef _DEBUG
#define OM_TRACE(...) trace(__VA_ARGS__)
#else
#define OM_TRACE(...) ((void)0)
#endif

namespace om::apo {

using common::SharedBlock;

namespace {

// A peer whose beat has been still this long is presumed stalled or dead.
constexpr ULONGLONG kOwnerTimeoutMs = 500;
// The app beats every second; older than this, nobody is reading the ring.
constexpr ULONGLONG kAppTimeoutMs = 5000;
// The chain is sized for this many channels at most: the LFX refuses wider formats at lock time,
// and a wider SFX passes audio through.
constexpr DWORD kMaxChainChannels = 8;

// CRegAPOProperties<1> ends in a zero-length array of extra interface IDs; with one interface it
// is meant to be empty.
#pragma warning(push)
#pragma warning(disable : 4815)
// Both roles read all input before writing output (the chain and a passthrough), so the engine
// may hand them one buffer for input and output.
constexpr auto kRegFlags = static_cast<APO_FLAG>(APO_FLAG_DEFAULT | APO_FLAG_INPLACE);
const CRegAPOProperties<1> kLfxReg(common::CLSID_OpenMicLfx, L"OpenMic voice chain", L"Galactrex", 1, 0,
                                   __uuidof(IAudioProcessingObject), kRegFlags);
const CRegAPOProperties<1> kSfxReg(common::CLSID_OpenMicSfx, L"OpenMic system effects", L"Galactrex", 1, 0,
                                   __uuidof(IAudioProcessingObject), kRegFlags);
#pragma warning(pop)

#ifdef OM_APO_TEST
#define OM_WIDEN2(x) L##x
#define OM_WIDEN(x) OM_WIDEN2(x)
#endif

// The test build keeps its files under the build tree and its mapping in the session namespace,
// so a non-elevated test never touches ProgramData or needs Global\ rights.
std::wstring apoDataDir() {
#ifdef OM_APO_TEST
    return OM_WIDEN(OM_APO_TEST_DATA_DIR);
#else
    return sys::dataDir();
#endif
}

std::wstring apoMappingName(const std::wstring& guid) {
    std::wstring name = sys::mappingName(guid);
#ifdef OM_APO_TEST
    if (!name.empty()) name = L"Local\\" + name.substr(name.find(L'\\') + 1);
#endif
    return name;
}

// Same names (and the same upper-case GUID rule) as the shipping paths, under the test folder.
std::wstring apoMicFile(const std::wstring& guid) {
#ifdef OM_APO_TEST
    return sys::micFileUnder(apoDataDir(), guid);
#else
    return sys::micFile(guid);
#endif
}

std::wstring apoBackupFile(const std::wstring& guid) {
#ifdef OM_APO_TEST
    return sys::backupFileUnder(apoDataDir(), guid);
#else
    return sys::backupFile(guid);
#endif
}

// Both per-mic files sit in a folder a user-writable process can write: anything over the
// parser's limit is refused without being read in full, anything but a plain file below the data
// folder is refused (sys/data_file.h), and the parsers treat the rest as hostile.
bool readSmallFile(const std::wstring& path, size_t maxBytes, std::string& text) {
    return sys::readDataFile(apoDataDir(), path, maxBytes, text);
}

bool loadSettings(const std::wstring& path, dsp::ChainParams& out) {
    std::string text;
    if (!readSmallFile(path, common::kMaxSettingsBytes, text)) return false;
    common::MicMeta meta{};
    return common::fromText(text, out, meta);
}

// The original CLSID of this role's slot, from the mic's backup. A missing, unreadable or
// malformed backup, or one written for another endpoint, means there is nothing to chain.
std::optional<GUID> originalFor(Role role, const std::wstring& path, const std::wstring& guid) {
    std::string text;
    common::Backup backup;
    if (!readSmallFile(path, common::kMaxBackupBytes, text) || !common::backupFromText(text, backup)) return std::nullopt;
    // Both are validated braced GUIDs, so an ASCII case-insensitive compare is exact.
    if (_wcsicmp(backup.endpointGuid.c_str(), guid.c_str()) != 0) return std::nullopt;
    return role == Role::Lfx ? common::originalLfx(backup) : common::originalSfx(backup);
}

// Only classes registered as audio processing objects are ever created as the vendor. The key is
// written by admins (driver and APO installs); the .backup that names the class sits in a folder
// standard users can write, and audiodg must not become a way to load any other COM server.
bool registeredApo(const GUID& clsid) {
    wchar_t id[40] = {};
    if (StringFromGUID2(clsid, id, 40) == 0) return false;
#ifdef OM_APO_TEST
    // Tests never write HKLM: their stand-in is HKCU\Software\GalactrexTest\<pid>.
    const HKEY root = HKEY_CURRENT_USER;
    const std::wstring key = L"Software\\GalactrexTest\\" + std::to_wstring(GetCurrentProcessId()) +
                             L"\\AudioProcessingObjects\\" + id;
#else
    const HKEY root = HKEY_LOCAL_MACHINE;
    const std::wstring key = std::wstring(L"SOFTWARE\\Classes\\AudioEngine\\AudioProcessingObjects\\") + id;
#endif
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    return true;
}

// Missing or unreadable settings must never colour the voice: unity through the dry path.
dsp::ChainParams safeBypass() {
    dsp::ChainParams p{};
    p.enabled = false;
    return p;
}

uint64_t newToken(const void* salt) {
    for (int attempt = 0; attempt < 4; ++attempt) {
        unsigned hi = 0, lo = 0;
        if (rand_s(&hi) != 0 || rand_s(&lo) != 0) break;
        const uint64_t t = (static_cast<uint64_t>(hi) << 32) | lo;
        if (t != 0) return t;
    }
    // rand_s only fails when the system RNG does; the token then only needs to differ from the
    // other instances in this process, which the object address guarantees.
    LARGE_INTEGER qpc{};
    QueryPerformanceCounter(&qpc);
    const uint64_t t = static_cast<uint64_t>(qpc.QuadPart) ^ reinterpret_cast<uintptr_t>(salt);
    return t != 0 ? t : 1;
}

// One format on its own: float32, and for the chain at most kMaxChainChannels. Negotiation and
// LockForProcess both use it, so the engine never settles on a format the lock would refuse.
bool acceptsFormat(const UNCOMPRESSEDAUDIOFORMAT& f, Role role) {
    return f.guidFormatType == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT && f.dwBytesPerSampleContainer == 4 &&
           f.dwValidBitsPerSample == 32 && f.dwSamplesPerFrame >= 1 &&
           (role == Role::Sfx || f.dwSamplesPerFrame <= kMaxChainChannels);
}

// SharedBlock::lfxSeen. The | 1 keeps a stamp from ever reading as "never", and applied to both
// sides it keeps the age from going negative.
void markLfx(SharedBlock& b, ULONGLONG now) {
    b.lfxSeen.store(static_cast<uint32_t>(now) | 1u, std::memory_order_relaxed);
}

bool lfxRunning(const SharedBlock& b, ULONGLONG now) {
    const uint32_t stamp = b.lfxSeen.load(std::memory_order_relaxed);
    return stamp != 0 && (static_cast<uint32_t>(now) | 1u) - stamp < kOwnerTimeoutMs;
}

bool sameFormat(const UNCOMPRESSEDAUDIOFORMAT& a, const UNCOMPRESSEDAUDIOFORMAT& b) {
    return a.guidFormatType == b.guidFormatType && a.dwSamplesPerFrame == b.dwSamplesPerFrame &&
           a.dwBytesPerSampleContainer == b.dwBytesPerSampleContainer &&
           a.dwValidBitsPerSample == b.dwValidBitsPerSample && a.fFramesPerSecond == b.fFramesPerSecond;
}

}  // namespace

ApoObject::ApoObject(Role role, IUnknown* outer)
    : CBaseAudioProcessingObject(role == Role::Lfx ? kLfxReg : kSfxReg), role_(role) {
    outer_ = outer ? outer : reinterpret_cast<IUnknown*>(static_cast<INonDelegatingUnknown*>(this));
    InterlockedIncrement(&g_objects);
}

ApoObject::~ApoObject() {
    releaseMapping();
    InterlockedDecrement(&g_objects);
}

HRESULT ApoObject::create(Role role, IUnknown* outer, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (outer && riid != __uuidof(IUnknown)) return CLASS_E_NOAGGREGATION;
    auto* p = new (std::nothrow) ApoObject(role, outer);
    if (!p) return E_OUTOFMEMORY;
    const HRESULT hr = p->NDQueryInterface(riid, ppv);
    p->NDRelease();
    return hr;
}

HRESULT ApoObject::NDQueryInterface(REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = nullptr;
    if (riid == __uuidof(IUnknown)) {
        *ppv = static_cast<INonDelegatingUnknown*>(this);
        NDAddRef();
        return S_OK;
    }
    if (riid == __uuidof(IAudioProcessingObject))
        *ppv = static_cast<IAudioProcessingObject*>(this);
    else if (riid == __uuidof(IAudioProcessingObjectRT))
        *ppv = static_cast<IAudioProcessingObjectRT*>(this);
    else if (riid == __uuidof(IAudioProcessingObjectConfiguration))
        *ppv = static_cast<IAudioProcessingObjectConfiguration*>(this);
    else if (riid == __uuidof(IAudioSystemEffects))
        *ppv = static_cast<IAudioSystemEffects*>(this);
    else
        return E_NOINTERFACE;
    AddRef();
    return S_OK;
}

ULONG ApoObject::NDAddRef() { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }

ULONG ApoObject::NDRelease() {
    const LONG r = InterlockedDecrement(&ref_);
    if (r == 0) delete this;
    return static_cast<ULONG>(r);
}

STDMETHODIMP ApoObject::Initialize(UINT32 cbDataSize, BYTE* pbyData) {
    if (m_bIsInitialized) return APOERR_ALREADY_INITIALIZED;
    if (!pbyData) return E_POINTER;

    // APOInitSystemEffects3 is not a superset of 2: pServiceProvider replaces two fields, so each
    // struct is read through its own layout. All three put pAPOEndpointProperties first.
    IPropertyStore* endpoint = nullptr;
    BOOL discoveryOnly = FALSE;
    [[maybe_unused]] const GUID* mode = nullptr;  // only the newer layouts carry one
    [[maybe_unused]] const char* layout = "APOInitSystemEffects";
    if (cbDataSize == sizeof(APOInitSystemEffects3)) {
        const auto* s = reinterpret_cast<const APOInitSystemEffects3*>(pbyData);
        endpoint = s->pAPOEndpointProperties;
        discoveryOnly = s->InitializeForDiscoveryOnly;
        mode = &s->AudioProcessingMode;
        layout = "APOInitSystemEffects3";
    } else if (cbDataSize == sizeof(APOInitSystemEffects2)) {
        const auto* s = reinterpret_cast<const APOInitSystemEffects2*>(pbyData);
        endpoint = s->pAPOEndpointProperties;
        discoveryOnly = s->InitializeForDiscoveryOnly;
        mode = &s->AudioProcessingMode;
        layout = "APOInitSystemEffects2";
    } else if (cbDataSize >= sizeof(APOInitSystemEffects)) {
        endpoint = reinterpret_cast<const APOInitSystemEffects*>(pbyData)->pAPOEndpointProperties;
    } else {
        return E_INVALIDARG;
    }

    try {
        std::wstring guid;
        if (endpoint) {
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(endpoint->GetValue(PKEY_AudioEndpoint_GUID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
                guid = pv.pwszVal;
            PropVariantClear(&pv);
        }
        // Every role traces (the engine gate counts instances per role and reads the modes), so the
        // trace folder is known even where nothing else is.
        dataDir_ = apoDataDir();
#ifdef _DEBUG
        wchar_t modeText[40] = L"n/a";
        if (mode && StringFromGUID2(*mode, modeText, 40) == 0) wcscpy_s(modeText, L"?");
        OM_TRACE("Initialize: %s (cb %u), mode %ls, discovery %d, endpoint %ls", layout, cbDataSize, modeText,
                 discoveryOnly ? 1 : 0, guid.empty() ? L"(none)" : guid.c_str());
#endif
        // Discovery only asks what the effect is; no audio will follow, so no vendor is created.
        if (discoveryOnly) {
            m_bIsInitialized = true;
            return S_OK;
        }

        mappingName_ = apoMappingName(guid);
        micFile_ = apoMicFile(guid);
        if (micFile_.empty() || mappingName_.empty())
            OM_TRACE("Initialize: endpoint GUID \"%ls\" unusable; running as safe bypass", guid.c_str());
        chainOriginal(guid, pbyData, cbDataSize);
    } catch (const std::bad_alloc&) {
        return E_OUTOFMEMORY;
    }
    m_bIsInitialized = true;
    return S_OK;
}

// Creates the vendor APO this role's slot held, if the backup names one. True when there was one
// to chain (whether or not that worked), so the caller knows a failure may need reporting.
bool ApoObject::chainOriginal(const std::wstring& guid, BYTE* initData, UINT32 cb) {
    const std::optional<GUID> original = originalFor(role_, apoBackupFile(guid), guid);
    if (!original) {
        OM_TRACE("Initialize: no vendor APO to chain");
        return false;
    }
#ifdef _DEBUG
    wchar_t clsid[40] = L"?";
    StringFromGUID2(*original, clsid, 40);
#endif
    if (!registeredApo(*original)) {
        OM_TRACE("Initialize: %ls is not a registered APO; never created, its slot runs as passthrough", clsid);
        inner_.refuse();
        return true;
    }
    [[maybe_unused]] const HRESULT hr = inner_.create(*original, initData, cb);
#ifdef _DEBUG
    if (FAILED(hr))
        OM_TRACE("Initialize: vendor %ls not created, hr 0x%08lx; its slot runs as passthrough", clsid,
                 static_cast<unsigned long>(hr));
    else
        OM_TRACE("Initialize: vendor %ls created and initialised", clsid);
#endif
    return true;
}

// After our own lock succeeded: the vendor's lock follows ours, and its failure never fails ours.
void ApoObject::lockInner(UINT32 numIn, APO_CONNECTION_DESCRIPTOR** in, UINT32 numOut, APO_CONNECTION_DESCRIPTOR** out) {
    [[maybe_unused]] const HRESULT hr = inner_.lock(numIn, in, numOut, out);
    if (inner_.created() && FAILED(hr))
        OM_TRACE("LockForProcess: vendor refused the lock, hr 0x%08lx; its slot runs as passthrough",
                 static_cast<unsigned long>(hr));
    if (inner_.failed() && block_) block_->chainFailed.store(1, std::memory_order_relaxed);
}

STDMETHODIMP ApoObject::LockForProcess(UINT32 u32NumInputConnections, APO_CONNECTION_DESCRIPTOR** ppInputConnections,
                                       UINT32 u32NumOutputConnections,
                                       APO_CONNECTION_DESCRIPTOR** ppOutputConnections) {
    if (u32NumInputConnections != 1 || u32NumOutputConnections != 1) return APOERR_NUM_CONNECTIONS_INVALID;
    if (!ppInputConnections || !ppOutputConnections || !ppInputConnections[0] || !ppOutputConnections[0] ||
        !ppInputConnections[0]->pFormat || !ppOutputConnections[0]->pFormat)
        return E_POINTER;

    UNCOMPRESSEDAUDIOFORMAT in{}, out{};
    if (FAILED(ppInputConnections[0]->pFormat->GetUncompressedAudioFormat(&in)) ||
        FAILED(ppOutputConnections[0]->pFormat->GetUncompressedAudioFormat(&out)))
        return APOERR_FORMAT_NOT_SUPPORTED;
    if (!sameFormat(in, out) || !acceptsFormat(in, role_)) return APOERR_FORMAT_NOT_SUPPORTED;

    const HRESULT hr = CBaseAudioProcessingObject::LockForProcess(u32NumInputConnections, ppInputConnections,
                                                                  u32NumOutputConnections, ppOutputConnections);
    if (FAILED(hr)) return hr;

    fs_ = in.fFramesPerSecond;
    channels_ = in.dwSamplesPerFrame;
    maxFrames_ = ppInputConnections[0]->u32MaxFrameCount;
    sfxChain_ = false;

    try {
        // The SFX takes any width, the chain at most kMaxChainChannels: a wider SFX stays passthrough.
        chainReady_ = channels_ <= kMaxChainChannels &&
                      chain_.prepare(fs_, static_cast<int>(channels_), static_cast<int>(maxFrames_));
        if (!chainReady_ && role_ == Role::Lfx) {
            OM_TRACE("LockForProcess: chain refused %.0f Hz / %u ch / %u frames", fs_, channels_, maxFrames_);
            CBaseAudioProcessingObject::UnlockForProcess();
            return APOERR_FORMAT_NOT_SUPPORTED;
        }
        if (chainReady_) {
            mono_.assign(maxFrames_, 0.0f);
            dsp::ChainParams params{};
            if (!loadSettings(micFile_, params)) {
                OM_TRACE("LockForProcess: no usable settings file; safe bypass until the app sends settings");
                params = safeBypass();
            }
            chain_.setParams(params);
            chain_.setBypass(false);
        }
        appliedSeq_ = 0;

        token_ = newToken(this);
        if (!mappingName_.empty()) {
            mapping_ = sys::createOrOpenMapping(mappingName_, &block_);
            if (!mapping_) OM_TRACE("LockForProcess: mapping unavailable (error %lu)", GetLastError());
        }
        if (block_) {
            const ULONGLONG now = GetTickCount64();
            seenBeat_ = block_->ownerBeat.load(std::memory_order_relaxed);
            seenBeatAt_ = now;
            // Stamped at lock, before any block runs, so an SFX ahead of this LFX in the graph
            // already stays passthrough for the stream's first block.
            if (role_ == Role::Lfx) markLfx(*block_, now);
            // Without the block the SFX cannot know whether an LFX runs, and passthrough never
            // processes the voice twice. APOProcess decides again on every block.
            sfxChain_ = role_ == Role::Sfx && chainReady_ && !lfxRunning(*block_, now);
        }
        lockInner(u32NumInputConnections, ppInputConnections, u32NumOutputConnections, ppOutputConnections);
        storeLatency();
    } catch (const std::bad_alloc&) {
        releaseMapping();
        CBaseAudioProcessingObject::UnlockForProcess();
        return E_OUTOFMEMORY;
    }
    if (role_ == Role::Sfx)
        OM_TRACE("LockForProcess: %.0f Hz / %u ch / %u frames, %s%s", fs_, channels_, maxFrames_,
                 sfxChain_ ? "chain (no LFX running)" : "passthrough", inner_.locked() ? " after the vendor SFX" : "");
    else
        OM_TRACE("LockForProcess: %.0f Hz / %u ch / %u frames, latency %d frames", fs_, channels_, maxFrames_,
                 chain_.latencyFrames());
    return S_OK;
}

STDMETHODIMP ApoObject::UnlockForProcess() {
    releaseMapping();
    latencyHns_.store(0, std::memory_order_relaxed);
    const HRESULT hr = CBaseAudioProcessingObject::UnlockForProcess();
    // The vendor's unlock follows ours, as its lock did.
    inner_.unlock();
    OM_TRACE("UnlockForProcess%s", inner_.failed() && inner_.created() ? " (the vendor APO had failed)" : "");
    return hr;
}

STDMETHODIMP ApoObject::Reset() {
    const HRESULT hr = CBaseAudioProcessingObject::Reset();
    if (SUCCEEDED(hr) && m_bIsLocked) {
        chain_.reset();
        inner_.reset();
    }
    return hr;
}

STDMETHODIMP ApoObject::GetLatency(HNSTIME* pTime) {
    if (!pTime) return E_POINTER;
    *pTime = latencyHns_.load(std::memory_order_relaxed);
    return S_OK;
}

// RT-safe; called wherever the chain's latency may have changed (lock and parameter changes).
// The vendor runs first, so the engine hears both delays.
void ApoObject::storeLatency() {
    if (fs_ <= 0.0) return;
    const int chainFrames = runsChain() ? chain_.latencyFrames() : 0;
    latencyHns_.store(static_cast<HNSTIME>(std::llround(chainFrames * 1e7 / fs_)) + inner_.latency(),
                      std::memory_order_relaxed);
}

HRESULT ApoObject::refuseFormats(IAudioMediaType* opposite, IAudioMediaType* requested,
                                 IAudioMediaType** supported) const {
    for (IAudioMediaType* t : {opposite, requested}) {
        if (!t) continue;
        UNCOMPRESSEDAUDIOFORMAT f{};
        if (FAILED(t->GetUncompressedAudioFormat(&f)) || !acceptsFormat(f, role_)) {
            if (supported) *supported = nullptr;
            return APOERR_FORMAT_NOT_SUPPORTED;
        }
    }
    return S_OK;
}

STDMETHODIMP ApoObject::IsInputFormatSupported(IAudioMediaType* pOutputFormat, IAudioMediaType* pRequestedInputFormat,
                                               IAudioMediaType** ppSupportedInputFormat) {
    const HRESULT hr = refuseFormats(pOutputFormat, pRequestedInputFormat, ppSupportedInputFormat);
    if (hr != S_OK) return hr;
    return CBaseAudioProcessingObject::IsInputFormatSupported(pOutputFormat, pRequestedInputFormat,
                                                              ppSupportedInputFormat);
}

STDMETHODIMP ApoObject::IsOutputFormatSupported(IAudioMediaType* pInputFormat, IAudioMediaType* pRequestedOutputFormat,
                                                IAudioMediaType** ppSupportedOutputFormat) {
    const HRESULT hr = refuseFormats(pInputFormat, pRequestedOutputFormat, ppSupportedOutputFormat);
    if (hr != S_OK) return hr;
    return CBaseAudioProcessingObject::IsOutputFormatSupported(pInputFormat, pRequestedOutputFormat,
                                                               ppSupportedOutputFormat);
}

// The owner hands the block back at once so a peer does not wait out the 500 ms timeout.
void ApoObject::releaseMapping() noexcept {
    if (block_) {
        uint64_t mine = token_;
        block_->ownerToken.compare_exchange_strong(mine, 0, std::memory_order_acq_rel, std::memory_order_relaxed);
    }
    sys::closeMapping(mapping_, block_);
    mapping_ = nullptr;
    block_ = nullptr;
}

STDMETHODIMP_(void) ApoObject::APOProcess(UINT32, APO_CONNECTION_PROPERTY** ppInputConnections, UINT32,
                                          APO_CONNECTION_PROPERTY** ppOutputConnections) {
    APO_CONNECTION_PROPERTY* in = ppInputConnections[0];
    APO_CONNECTION_PROPERTY* out = ppOutputConnections[0];
    const UINT32 frames = in->u32ValidFrameCount < maxFrames_ ? in->u32ValidFrameCount : maxFrames_;

    // The vendor runs first, in the engine's floating-point mode; without one (or after it
    // failed) mid is the engine's input itself.
    APO_CONNECTION_PROPERTY mid;
    inner_.process(in, &mid);
    if (inner_.failed() && block_) block_->chainFailed.store(1, std::memory_order_relaxed);

    const auto* src = reinterpret_cast<const float*>(mid.pBuffer);
    auto* dst = reinterpret_cast<float*>(out->pBuffer);
    const size_t bytes = static_cast<size_t>(frames) * channels_ * sizeof(float);
    const bool valid = mid.u32BufferFlags == BUFFER_VALID;
    out->u32ValidFrameCount = frames;

    SharedBlock* b = block_;
    if (role_ == Role::Lfx) {
        if (b) markLfx(*b, GetTickCount64());
    } else {
        const bool chain = chainReady_ && b && !lfxRunning(*b, GetTickCount64());
        if (chain != sfxChain_) {
            sfxChain_ = chain;
            if (chain) {
                // The chain sat idle while the LFX ran; whatever state it holds is from back then.
                chain_.reset();
            } else {
                // The LFX is back: hand it the block now instead of after the owner timeout.
                uint64_t mine = token_;
                if (b) b->ownerToken.compare_exchange_strong(mine, 0, std::memory_order_acq_rel, std::memory_order_relaxed);
            }
            storeLatency();
        }
        if (!sfxChain_) {
            if (valid && dst != src) std::memcpy(dst, src, bytes);
            out->u32BufferFlags = valid ? BUFFER_VALID : BUFFER_SILENT;
            return;
        }
    }

    // The engine thread's FP mode belongs to the engine; denormal flushing is ours for this call only.
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(csr | _MM_FLUSH_ZERO_ON | _MM_DENORMALS_ZERO_ON);

    if (b) applyShared(*b);
    if (valid) {
        chain_.process(src, dst, static_cast<int>(frames));
    } else {
        // Silence still runs through the chain so detectors, filters and the limiter delay decay.
        std::memset(dst, 0, bytes);
        chain_.process(dst, dst, static_cast<int>(frames));
    }
    out->u32BufferFlags = BUFFER_VALID;
    if (b) publish(*b, dst, frames);

    _mm_setcsr(csr);
}

void ApoObject::applyShared(const SharedBlock& b) {
    // A fresh block is all zeros: seq 0 and version 0 mean the app has not written yet, and the
    // settings file stays in charge.
    const uint64_t current = b.paramSeq.load(std::memory_order_relaxed);
    if (current != 0 && current != appliedSeq_) {
        dsp::ChainParams p;
        uint64_t seq = 0;
        if (common::tryReadParams(b, p, seq) && p.version != 0) {
            chain_.setParams(p);
            appliedSeq_ = seq;
            storeLatency();
        }
    }
    chain_.setBypass(b.abBypass.load(std::memory_order_relaxed) != 0);
}

void ApoObject::publish(SharedBlock& b, const float* out, UINT32 frames) {
    const ULONGLONG now = GetTickCount64();
    uint64_t owner = b.ownerToken.load(std::memory_order_acquire);
    if (owner != token_) {
        const uint64_t beat = b.ownerBeat.load(std::memory_order_relaxed);
        if (beat != seenBeat_) {
            seenBeat_ = beat;
            seenBeatAt_ = now;
        }
        if (owner != 0 && now - seenBeatAt_ < kOwnerTimeoutMs) return;
        if (!b.ownerToken.compare_exchange_strong(owner, token_, std::memory_order_acq_rel, std::memory_order_acquire))
            return;  // a peer took it first
    }
    b.ownerBeat.fetch_add(1, std::memory_order_relaxed);

    // Seqlock like paramSeq. An owner that died mid-write leaves the count odd; starting from the
    // next even value keeps odd meaning "being written".
    uint64_t seq = b.meterSeq.load(std::memory_order_relaxed);
    seq += seq & 1u;
    b.meterSeq.store(seq + 1, std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_release);
    b.taps = chain_.taps();
    b.sampleRate = static_cast<uint32_t>(std::lround(fs_));
    b.channels = channels_;
    b.latencyFrames = static_cast<uint32_t>(chain_.latencyFrames());
    b.meterSeq.store(seq + 2, std::memory_order_release);

    // The app may have stamped its beat after `now` was read, so compare without subtracting.
    const ULONGLONG appBeat = b.appHeartbeat.load(std::memory_order_relaxed);
    if (appBeat + kAppTimeoutMs < now) return;
    const UINT32 ch = channels_;
    const float scale = 1.0f / static_cast<float>(ch);
    for (UINT32 k = 0; k < frames; ++k) {
        float sum = 0.0f;
        for (UINT32 c = 0; c < ch; ++c) sum += out[static_cast<size_t>(k) * ch + c];
        mono_[k] = sum * scale;
    }
    common::ringPush(b, mono_.data(), frames);
}

#ifdef _DEBUG
// Never called from APOProcess: it opens and writes a file.
void ApoObject::trace(const char* fmt, ...) const {
    if (dataDir_.empty()) return;
    char buf[512];
    SYSTEMTIME t;
    GetLocalTime(&t);
    int n = std::snprintf(buf, sizeof(buf), "%02u:%02u:%02u.%03u pid=%lu apo=%p %s ", t.wHour, t.wMinute, t.wSecond,
                          t.wMilliseconds, GetCurrentProcessId(), static_cast<const void*>(this),
                          role_ == Role::Lfx ? "lfx" : "sfx");
    if (n < 0) return;
    va_list va;
    va_start(va, fmt);
    const int m = std::vsnprintf(buf + n, sizeof(buf) - static_cast<size_t>(n) - 2, fmt, va);
    va_end(va);
    n = m < 0 ? n : std::min(n + m, static_cast<int>(sizeof(buf)) - 3);
    buf[n++] = '\r';
    buf[n++] = '\n';
    const std::wstring path = dataDir_ + L"\\trace.log";
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(h, buf, static_cast<DWORD>(n), &written, nullptr);
    CloseHandle(h);
}
#endif

}  // namespace om::apo
