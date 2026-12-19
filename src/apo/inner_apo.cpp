#include "apo/inner_apo.h"

#include "common/ids.h"

#include <objbase.h>

#include <cstddef>
#include <cstring>
#include <new>

namespace om::apo {

namespace {

// The controlling IUnknown of the aggregate: the vendor's delegating AddRef/Release/QueryInterface
// land here, and every interface other than IUnknown comes from the vendor's non-delegating one.
class Controller final : public IUnknown {
public:
    IUnknown* inner = nullptr;  // the vendor's non-delegating IUnknown, owned

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == __uuidof(IUnknown)) {
            *ppv = static_cast<IUnknown*>(this);
            AddRef();
            return S_OK;
        }
        if (!inner) {
            *ppv = nullptr;
            return E_NOINTERFACE;
        }
        return inner->QueryInterface(riid, ppv);
    }
    STDMETHODIMP_(ULONG) AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&ref_)); }
    STDMETHODIMP_(ULONG) Release() override {
        const LONG r = InterlockedDecrement(&ref_);
        if (r == 0) {
            // Guard against the vendor's destructor calling back into this object.
            ref_ = 1;
            IUnknown* i = inner;
            inner = nullptr;
            if (i) i->Release();
            delete this;
        }
        return static_cast<ULONG>(r);
    }

private:
    LONG ref_ = 1;
};

// Hardware faults raised inside the vendor's own code on this thread. Stack overflow is left out
// (the stack would need re-arming with _resetstkoflw before it could be trusted again), and so are
// C++ exceptions, which must never cross a COM boundary and whose unwinding the vendor owns.
bool containable(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_DATATYPE_MISALIGNMENT:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_INT_OVERFLOW:
        case EXCEPTION_FLT_DENORMAL_OPERAND:
        case EXCEPTION_FLT_DIVIDE_BY_ZERO:
        case EXCEPTION_FLT_INEXACT_RESULT:
        case EXCEPTION_FLT_INVALID_OPERATION:
        case EXCEPTION_FLT_OVERFLOW:
        case EXCEPTION_FLT_STACK_CHECK:
        case EXCEPTION_FLT_UNDERFLOW:
            return true;
        default:
            return false;
    }
}

// No C++ objects with destructors in here: __try cannot share a function with C++ unwinding.
bool guardedProcess(IAudioProcessingObjectRT* rt, APO_CONNECTION_PROPERTY* in, APO_CONNECTION_PROPERTY* out) {
    __try {
        rt->APOProcess(1, &in, 1, &out);
        return true;
    } __except (containable(GetExceptionCode()) ? EXCEPTION_EXECUTE_HANDLER : EXCEPTION_CONTINUE_SEARCH) {
        return false;
    }
}

}  // namespace

InnerApo::~InnerApo() {
    unlock();
    release();
}

void InnerApo::release() {
    if (faulted_.load(std::memory_order_relaxed)) {
        // Calling into a vendor object that faulted could fault again, outside any guard: it is
        // dropped without a Release (a deliberate leak of one object).
        apo_ = nullptr;
        rt_ = nullptr;
        cfg_ = nullptr;
        outer_ = nullptr;
        return;
    }
    if (rt_) rt_->Release();
    if (cfg_) cfg_->Release();
    if (apo_) apo_->Release();
    if (outer_) outer_->Release();
    rt_ = nullptr;
    cfg_ = nullptr;
    apo_ = nullptr;
    outer_ = nullptr;
}

HRESULT InnerApo::create(REFCLSID original, BYTE* initData, UINT32 cb) {
    if (outer_) return APOERR_ALREADY_INITIALIZED;
    failed_ = true;  // until every step below has succeeded
    // Hosting OpenMic inside OpenMic would recurse on every Initialize.
    if (original == common::CLSID_OpenMicLfx || original == common::CLSID_OpenMicSfx) return E_INVALIDARG;
    if (!initData || cb < sizeof(APOInitBaseStruct)) return E_INVALIDARG;

    auto* controller = new (std::nothrow) Controller;
    if (!controller) return E_OUTOFMEMORY;
    HRESULT hr = CoCreateInstance(original, controller, CLSCTX_INPROC_SERVER, __uuidof(IUnknown),
                                  reinterpret_cast<void**>(&controller->inner));
    if (FAILED(hr) || !controller->inner) {
        controller->inner = nullptr;
        controller->Release();
        return FAILED(hr) ? hr : E_NOINTERFACE;
    }
    outer_ = controller;

    // Every interface handed out by the aggregate holds a reference on the controller, not on
    // the vendor object itself, so releasing them and then the controller frees the vendor.
    hr = outer_->QueryInterface(__uuidof(IAudioProcessingObject), reinterpret_cast<void**>(&apo_));
    if (SUCCEEDED(hr)) hr = outer_->QueryInterface(__uuidof(IAudioProcessingObjectRT), reinterpret_cast<void**>(&rt_));
    if (SUCCEEDED(hr))
        hr = outer_->QueryInterface(__uuidof(IAudioProcessingObjectConfiguration), reinterpret_cast<void**>(&cfg_));
    if (FAILED(hr) || !apo_ || !rt_ || !cfg_) {
        release();
        return FAILED(hr) ? hr : E_NOINTERFACE;
    }

    try {
        std::vector<BYTE> init(initData, initData + cb);
        std::memcpy(init.data() + offsetof(APOInitBaseStruct, clsid), &original, sizeof(CLSID));
        hr = apo_->Initialize(cb, init.data());
    } catch (const std::bad_alloc&) {
        hr = E_OUTOFMEMORY;
    }
    if (FAILED(hr)) {
        release();
        return hr;
    }
    failed_ = false;
    return S_OK;
}

HRESULT InnerApo::lock(UINT32 numIn, APO_CONNECTION_DESCRIPTOR** in, UINT32 numOut, APO_CONNECTION_DESCRIPTOR** out) {
    if (!cfg_ || faulted_.load(std::memory_order_relaxed)) return S_FALSE;
    if (locked_) return APOERR_APO_LOCKED;
    // Each lock is judged on its own: a format refused at an earlier lock says nothing about this
    // one. (A failed create never gets here: it leaves no cfg_, and failed_ stays set.)
    failed_ = false;
    if (numIn != 1 || numOut != 1 || !in || !out || !in[0] || !out[0] || !in[0]->pFormat || !out[0]->pFormat) {
        failed_ = true;
        return E_INVALIDARG;
    }

    // The vendor sits between the same two formats we do; both questions must get a plain yes
    // (S_FALSE would mean "only something else").
    IAudioMediaType* suggested = nullptr;
    HRESULT hr = apo_->IsInputFormatSupported(out[0]->pFormat, in[0]->pFormat, &suggested);
    if (suggested) suggested->Release();
    if (hr == S_OK) {
        suggested = nullptr;
        hr = apo_->IsOutputFormatSupported(in[0]->pFormat, out[0]->pFormat, &suggested);
        if (suggested) suggested->Release();
    }
    if (hr != S_OK) {
        failed_ = true;
        return SUCCEEDED(hr) ? APOERR_FORMAT_NOT_SUPPORTED : hr;
    }

    UNCOMPRESSEDAUDIOFORMAT f{};
    hr = in[0]->pFormat->GetUncompressedAudioFormat(&f);
    if (FAILED(hr) || f.dwBytesPerSampleContainer != sizeof(float) || f.dwSamplesPerFrame == 0) {
        failed_ = true;
        return FAILED(hr) ? hr : APOERR_FORMAT_NOT_SUPPORTED;
    }
    maxFrames_ = in[0]->u32MaxFrameCount;
    channels_ = f.dwSamplesPerFrame;
    try {
        buffer_.assign(static_cast<size_t>(maxFrames_) * channels_, 0.0f);
    } catch (const std::bad_alloc&) {
        failed_ = true;
        return E_OUTOFMEMORY;
    }

    // The vendor reads the engine's input and writes our buffer, never the engine's output: with
    // in-place engine buffers that output is the input, which our own stage still has to read.
    APO_CONNECTION_DESCRIPTOR mine{APO_CONNECTION_BUFFER_TYPE_EXTERNAL, reinterpret_cast<UINT_PTR>(buffer_.data()),
                                   maxFrames_, out[0]->pFormat, APO_CONNECTION_DESCRIPTOR_SIGNATURE};
    APO_CONNECTION_DESCRIPTOR* mineList = &mine;
    hr = cfg_->LockForProcess(1, in, 1, &mineList);
    if (FAILED(hr)) {
        failed_ = true;
        return hr;
    }
    HNSTIME latency = 0;
    latencyHns_ = SUCCEEDED(apo_->GetLatency(&latency)) && latency > 0 ? latency : 0;
    locked_ = true;
    return S_OK;
}

void InnerApo::process(APO_CONNECTION_PROPERTY* in, APO_CONNECTION_PROPERTY* out) {
    if (!locked_ || faulted_.load(std::memory_order_relaxed)) {
        *out = *in;
        return;
    }
    const UINT32 frames = in->u32ValidFrameCount < maxFrames_ ? in->u32ValidFrameCount : maxFrames_;
    // The engine's own property is not handed over: the vendor gets the clamped count.
    APO_CONNECTION_PROPERTY vin = *in;
    vin.u32ValidFrameCount = frames;
    APO_CONNECTION_PROPERTY vout{reinterpret_cast<UINT_PTR>(buffer_.data()), 0, BUFFER_INVALID,
                                 APO_CONNECTION_PROPERTY_SIGNATURE};
    if (!guardedProcess(rt_, &vin, &vout)) {
        faulted_.store(true, std::memory_order_relaxed);
        *out = *in;
        return;
    }
    // A vendor that reports fewer frames than it was given leaves the rest of our buffer stale.
    const UINT32 got = vout.u32ValidFrameCount < frames ? vout.u32ValidFrameCount : frames;
    if (got < frames)
        std::memset(buffer_.data() + static_cast<size_t>(got) * channels_, 0,
                    static_cast<size_t>(frames - got) * channels_ * sizeof(float));
    out->pBuffer = reinterpret_cast<UINT_PTR>(buffer_.data());
    out->u32ValidFrameCount = frames;
    out->u32BufferFlags = vout.u32BufferFlags == BUFFER_VALID ? BUFFER_VALID : BUFFER_SILENT;
    out->u32Signature = APO_CONNECTION_PROPERTY_SIGNATURE;
}

void InnerApo::unlock() {
    if (!locked_) return;
    locked_ = false;
    if (!faulted_.load(std::memory_order_relaxed)) cfg_->UnlockForProcess();
}

void InnerApo::reset() {
    if (locked_ && !faulted_.load(std::memory_order_relaxed)) apo_->Reset();
}

}  // namespace om::apo
