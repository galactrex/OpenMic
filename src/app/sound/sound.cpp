#include "app/sound/sound.h"

#include <windows.h>

#include <audioclient.h>
#include <ks.h>
#include <ksmedia.h>
#include <mmdeviceapi.h>
#include <mmreg.h>
#include <wrl/client.h>

#include <algorithm>
#include <new>

namespace om::sound {

using Microsoft::WRL::ComPtr;

namespace {

constexpr REFERENCE_TIME kRecordBuffer = 10000000;  // 1 s, in 100 ns: a busy PC loses nothing
constexpr REFERENCE_TIME kPlayBuffer = 1000000;     // 0.1 s

struct Com {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~Com() {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

struct MixFormat {
    WAVEFORMATEX* wf = nullptr;
    ~MixFormat() { CoTaskMemFree(wf); }
    bool isFloat32() const {
        return wf && wf->wBitsPerSample == 32 &&
               (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                 reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(wf)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));
    }
};

}  // namespace

void Recorder::start(const std::wstring& guid, bool keep) {
    stop();
    quit_ = failed_ = false;
    keep_ = keep;
    in_.clear();
    fs_ = 0;
    channels_ = 0;
    thread_ = std::thread([this, guid] {
        try {
            run(guid);
        } catch (const std::bad_alloc&) {
            failed_ = true;
        }
    });
}

void Recorder::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
}

bool Recorder::read(std::vector<float>& out, double& fs, int& channels) {
    const std::lock_guard lock(mutex_);
    out.insert(out.end(), in_.begin(), in_.end());
    in_.clear();
    fs = fs_;
    channels = channels_;
    return !failed_;
}

void Recorder::run(std::wstring guid) {
    const Com com;
    ComPtr<IMMDeviceEnumerator> list;
    ComPtr<IMMDevice> mic;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    MixFormat format;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&list));
    if (SUCCEEDED(hr)) hr = list->GetDevice((L"{0.0.1.00000000}." + guid).c_str(), &mic);
    if (SUCCEEDED(hr)) hr = mic->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    if (SUCCEEDED(hr)) hr = client->GetMixFormat(&format.wf);
    if (SUCCEEDED(hr) && !format.isFloat32()) hr = AUDCLNT_E_UNSUPPORTED_FORMAT;
    if (SUCCEEDED(hr)) hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, kRecordBuffer, 0, format.wf, nullptr);
    if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&capture));
    if (SUCCEEDED(hr)) hr = client->Start();
    if (SUCCEEDED(hr)) {
        const std::lock_guard lock(mutex_);
        fs_ = double(format.wf->nSamplesPerSec);
        channels_ = int(format.wf->nChannels);
    }
    while (SUCCEEDED(hr) && !quit_) {
        Sleep(10);
        UINT32 waiting = 0;
        while (SUCCEEDED(hr = capture->GetNextPacketSize(&waiting)) && waiting > 0) {
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            if (FAILED(hr = capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) break;
            if (keep_) {
                const std::lock_guard lock(mutex_);
                const size_t n = size_t(frames) * format.wf->nChannels;
                const float* f = reinterpret_cast<const float*>(data);
                if (flags & AUDCLNT_BUFFERFLAGS_SILENT)
                    in_.insert(in_.end(), n, 0.f);
                else
                    in_.insert(in_.end(), f, f + n);
            }
            capture->ReleaseBuffer(frames);
        }
    }
    if (client) client->Stop();
    if (FAILED(hr)) failed_ = true;
}

void Player::play(std::shared_ptr<const std::vector<float>> clip, double fs, size_t from) {
    stop();
    quit_ = false;
    at_ = clip && from < clip->size() ? (long long)from : -1;
    if (at_ < 0) return;
    thread_ = std::thread([this, clip = std::move(clip), fs, from] { run(clip, fs, from); });
}

void Player::stop() {
    quit_ = true;
    if (thread_.joinable()) thread_.join();
    at_ = -1;
}

void Player::run(std::shared_ptr<const std::vector<float>> clip, double fs, size_t from) {
    const Com com;
    ComPtr<IMMDeviceEnumerator> list;
    ComPtr<IMMDevice> out;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioRenderClient> render;
    ComPtr<IAudioClock> clock;
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
    wf.nChannels = 2;
    wf.nSamplesPerSec = DWORD(fs);
    wf.wBitsPerSample = 32;
    wf.nBlockAlign = 8;
    wf.nAvgBytesPerSec = wf.nSamplesPerSec * wf.nBlockAlign;
    UINT32 size = 0;
    UINT64 clockHz = 0;
    // Windows converts the mic's rate to the output's.
    constexpr DWORD kFlags = AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&list));
    if (SUCCEEDED(hr)) hr = list->GetDefaultAudioEndpoint(eRender, eConsole, &out);
    if (SUCCEEDED(hr)) hr = out->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, &client);
    if (SUCCEEDED(hr)) hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, kFlags, kPlayBuffer, 0, &wf, nullptr);
    if (SUCCEEDED(hr)) hr = client->GetBufferSize(&size);
    if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&render));
    if (SUCCEEDED(hr)) hr = client->GetService(IID_PPV_ARGS(&clock));
    if (SUCCEEDED(hr)) hr = clock->GetFrequency(&clockHz);

    size_t next = from;
    const auto fill = [&] {
        UINT32 queued = 0;
        if (FAILED(hr = client->GetCurrentPadding(&queued))) return;
        const UINT32 n = UINT32(std::min<size_t>(size - queued, clip->size() - next));
        BYTE* data = nullptr;
        if (n == 0 || FAILED(hr = render->GetBuffer(n, &data))) return;
        float* f = reinterpret_cast<float*>(data);
        for (UINT32 i = 0; i < n; ++i) f[i * 2] = f[i * 2 + 1] = (*clip)[next + i];
        next += n;
        hr = render->ReleaseBuffer(n, 0);
    };
    if (SUCCEEDED(hr)) fill();
    if (SUCCEEDED(hr)) hr = client->Start();
    while (SUCCEEDED(hr) && !quit_) {
        Sleep(10);
        fill();
        UINT64 played = 0;
        if (FAILED(hr) || FAILED(hr = clock->GetPosition(&played, nullptr)) || clockHz == 0) break;
        const size_t at = from + size_t(double(played) / double(clockHz) * fs);
        if (at >= clip->size()) break;
        at_ = (long long)at;
    }
    if (client) client->Stop();
    at_ = -1;
}

}  // namespace om::sound
