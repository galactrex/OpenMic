#include "app/ui/model.h"

#include "app/ui/voiceprint.h"
#include "common/settings_file.h"
#include "sys/paths.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwctype>
#include <string>

namespace om::ui {

namespace {

constexpr size_t kMaxVoiceNameBytes = sizeof(common::MicMeta::voice) - 1;

std::string utf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(std::max(n, 0)), '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring wide(std::string_view s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(std::max(n, 0)), L'\0');
    if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

bool sameName(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_EQUAL;
}

// A file of at most kMaxSettingsBytes; false if missing, larger or unreadable.
bool readSmallFile(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    out.assign(common::kMaxSettingsBytes + 1, '\0');
    size_t got = 0;
    bool ok = true;
    while (got < out.size()) {
        DWORD n = 0;
        if (!ReadFile(f, out.data() + got, DWORD(out.size() - got), &n, nullptr)) {
            ok = false;
            break;
        }
        if (n == 0) break;
        got += n;
    }
    CloseHandle(f);
    if (!ok || got > common::kMaxSettingsBytes) return false;
    out.resize(got);
    return true;
}

bool loadSettings(const std::wstring& path, dsp::ChainParams& p, common::MicMeta& meta) {
    std::string text;
    return readSmallFile(path, text) && common::fromText(text, p, meta);
}

DWORD writeAll(HANDLE f, const std::string& text) {
    DWORD written = 0;
    if (!WriteFile(f, text.data(), DWORD(text.size()), &written, nullptr)) return GetLastError();
    return written == text.size() ? ERROR_SUCCESS : ERROR_WRITE_FAULT;
}

// Replaces path through a side file, so a crash mid-write never leaves half a settings file
// for the APO to read.
DWORD replaceFile(const std::wstring& path, const std::string& text) {
    const std::wstring side = path + L".new";
    HANDLE f = CreateFileW(side.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return GetLastError();
    DWORD e = writeAll(f, text);
    if (e == ERROR_SUCCESS && !FlushFileBuffers(f)) e = GetLastError();
    CloseHandle(f);
    if (e == ERROR_SUCCESS && !MoveFileExW(side.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        e = GetLastError();
    if (e != ERROR_SUCCESS) DeleteFileW(side.c_str());
    return e;
}

bool plainFileName(std::wstring_view n) {
    if (n.empty() || n.size() > kMaxVoiceNameBytes || n == L"." || n == L"..") return false;
    if (n.front() == L' ' || n.back() == L' ' || n.back() == L'.') return false;
    for (wchar_t c : n)
        if (c < 0x20 || std::wcschr(L"\\/:*?\"<>|", c)) return false;
    // Device names stay devices whatever the extension.
    std::wstring stem(n.substr(0, n.find(L'.')));
    for (const wchar_t* dev : {L"CON", L"PRN", L"AUX", L"NUL", L"COM1", L"COM2", L"COM3", L"COM4", L"COM5", L"COM6",
                               L"COM7", L"COM8", L"COM9", L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6",
                               L"LPT7", L"LPT8", L"LPT9"})
        if (sameName(stem, dev)) return false;
    return true;
}

dsp::ChainParams withPower(dsp::ChainParams p, bool enabled) {
    p.enabled = enabled;
    return p;
}

struct StageStep {
    float coarse, fine;
};

StageStep stepOf(Stage s) {
    switch (s) {
    case Stage::RumbleCut: return {5.f, 1.f};
    case Stage::Gate: return {1.f, 0.2f};
    case Stage::DeEsser: return {100.f, 20.f};
    case Stage::Compressor: return {0.5f, 0.1f};
    case Stage::Limiter: return {0.1f, 0.02f};
    case Stage::Output: return {0.5f, 0.1f};
    }
    return {1.f, 0.1f};
}

}  // namespace

StageRange stageRange(Stage s) {
    // The same limits as dsp::clamp (params.cpp); a test holds the two together.
    const float step = stepOf(s).coarse;
    switch (s) {
    case Stage::RumbleCut: return {20.f, 200.f, step};
    case Stage::Gate: return {-90.f, 0.f, step};
    case Stage::DeEsser: return {4000.f, 10000.f, step};
    case Stage::Compressor: return {1.f, 20.f, step};
    case Stage::Limiter: return {-12.f, 0.f, step};
    case Stage::Output: break;
    }
    return {-12.f, 12.f, step};
}

namespace {

float& stageField(dsp::ChainParams& p, Stage s) {
    switch (s) {
    case Stage::RumbleCut: return p.rumbleHz;
    case Stage::Gate: return p.gateThreshDb;
    case Stage::DeEsser: return p.essFreqHz;
    case Stage::Compressor: return p.compRatio;
    case Stage::Limiter: return p.limCeilingDb;
    case Stage::Output: break;
    }
    return p.outGainDb;
}

bool isCut(dsp::BandType t) { return t == dsp::BandType::LowCut || t == dsp::BandType::HighCut; }

}  // namespace

UiModel::UiModel(std::wstring dataDir, ParamSink& link) : dataDir_(std::move(dataDir)), link_(link) {
    params_ = dsp::preset(dsp::Voice::Flat);  // a new mic starts as it sounds; the voices are options
    loadVoices();
}

UiModel::~UiModel() { flush(); }

void UiModel::loadVoices() {
    voices_.clear();
    for (dsp::Voice v : {dsp::Voice::Flat, dsp::Voice::Everyday, dsp::Voice::Broadcast, dsp::Voice::PodcastWarm,
                         dsp::Voice::SingerAir, dsp::Voice::Rap, dsp::Voice::GamingClear, dsp::Voice::LateNight})
        voices_.push_back({wide(dsp::voiceName(v)), dsp::preset(v), true});
    std::vector<VoiceEntry> mine;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dataDir_ + L"\\voices\\*.omic").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) continue;
            std::wstring file = fd.cFileName;
            std::wstring name = file.substr(0, file.size() - 5);
            dsp::ChainParams p{};
            common::MicMeta meta{};
            // A file that does not parse is left alone and not offered.
            if (plainFileName(name) && loadSettings(dataDir_ + L"\\voices\\" + file, p, meta))
                mine.push_back({name, dsp::clamp(p), false});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(mine.begin(), mine.end(), [](const VoiceEntry& a, const VoiceEntry& b) {
        return CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE) == CSTR_LESS_THAN;
    });
    voices_.insert(voices_.end(), mine.begin(), mine.end());
}

void UiModel::selectMic(std::wstring_view endpointGuid) {
    flush();
    ab_ = false;
    link_.setAB(false);
    mic_ = endpointGuid;
    voice_ = 0;
    params_ = dsp::preset(dsp::Voice::Flat);  // a new mic starts as it sounds; the voices are options
    dsp::ChainParams p{};
    common::MicMeta meta{};
    const std::wstring path = sys::micFileUnder(dataDir_, mic_);
    if (!path.empty() && loadSettings(path, p, meta)) {
        params_ = dsp::clamp(p);
        const std::wstring name = wide(meta.voice);
        for (size_t i = 0; i < voices_.size(); ++i)
            if (sameName(voices_[i].name, name)) voice_ = i;
    }
    band_ = -1;
    auto_ = beforeAuto_ = std::nullopt;
    linkDirty_ = true;
    fileDirty_ = false;
    lastPush_ = -1e9;
}

void UiModel::clickPreset(dsp::Voice v) {
    const std::wstring name = wide(dsp::voiceName(v));
    for (size_t i = 0; i < voices_.size(); ++i)
        if (voices_[i].builtIn && voices_[i].name == name) clickVoice(i);
}

void UiModel::clickVoice(size_t index) {
    if (index >= voices_.size()) return;
    voice_ = index;
    params_ = withPower(voices_[index].params, params_.enabled);
    auto_ = beforeAuto_ = std::nullopt;
    changed();
}

void UiModel::applyAuto(const dsp::ChainParams& p) {
    beforeAuto_ = params_;
    params_ = withPower(p, params_.enabled);
    changed();
    auto_ = params_;  // as the clamp left them
    band_ = -1;
}

void UiModel::undoAuto() {
    if (!beforeAuto_) return;
    params_ = withPower(*beforeAuto_, params_.enabled);
    auto_ = beforeAuto_ = std::nullopt;
    changed();
}

bool UiModel::byAuto() const { return auto_ && dsp::sameSettings(params_, withPower(*auto_, params_.enabled)); }

bool UiModel::saveAsNewVoice(std::wstring_view name) {
    if (!plainFileName(name) || utf8(name).size() > kMaxVoiceNameBytes) return false;
    for (const VoiceEntry& v : voices_)
        if (sameName(v.name, name)) return false;
    const std::wstring dir = dataDir_ + L"\\voices";
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    common::MicMeta meta{};
    const std::string voiceUtf8 = utf8(name);
    std::memcpy(meta.voice, voiceUtf8.data(), voiceUtf8.size());
    std::string text;
    try {
        text = common::toText(withPower(params_, true), meta);
    } catch (const std::bad_alloc&) {
        return false;
    }
    const std::wstring path = dir + L"\\" + std::wstring(name) + L".omic";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    const DWORD e = writeAll(f, text);
    CloseHandle(f);
    if (e != ERROR_SUCCESS) {
        DeleteFileW(path.c_str());
        return false;
    }
    loadVoices();
    for (size_t i = 0; i < voices_.size(); ++i)
        if (!voices_[i].builtIn && sameName(voices_[i].name, name)) voice_ = i;
    auto_ = beforeAuto_ = std::nullopt;
    // The mic's file names its voice: save that too.
    fileDirty_ = true;
    lastChange_ = now_;
    return true;
}

bool UiModel::edited() const {
    return !dsp::sameSettings(params_, withPower(voices_[voice_].params, params_.enabled));
}

void UiModel::selectBand(int band) { band_ = band >= 0 && band < 8 ? band : -1; }

void UiModel::dragBand(int band, float freqHz, float gainDb) {
    if (band < 0 || band >= 8) return;
    dsp::BandParams& b = params_.bands[band];
    b.freqHz = freqHz;
    if (!isCut(b.type)) b.gainDb = gainDb;
    band_ = band;
    changed();
}

void UiModel::dragBandTo(int band, float x, float y, const PrintMap& map) {
    dragBand(band, float(map.freqAt(x)), float(map.gainAt(y)));
}

void UiModel::wheelBand(int band, int notches) {
    if (band < 0 || band >= 8 || notches == 0) return;
    params_.bands[band].q *= std::pow(1.1f, float(notches));
    band_ = band;
    changed();
}

void UiModel::resetBand(int band) {
    if (band < 0 || band >= 8) return;
    params_.bands[band] = voices_[voice_].params.bands[band];
    band_ = band;
    changed();
}

void UiModel::nextBand(bool backwards) {
    for (int i = 1; i <= 8; ++i) {
        const int start = band_ < 0 ? (backwards ? 8 : -1) : band_;
        const int b = ((start + (backwards ? -i : i)) % 8 + 8) % 8;
        if (params_.bands[b].type != dsp::BandType::Off) {
            band_ = b;
            return;
        }
    }
    band_ = -1;
}

void UiModel::nudgeBand(int right, int up, bool fine) {
    if (band_ < 0) return;
    dsp::BandParams& b = params_.bands[band_];
    if (right) b.freqHz *= std::pow(2.f, float(right) / (fine ? 48.f : 12.f));
    if (up && !isCut(b.type)) b.gainDb += float(up) * (fine ? 0.1f : 0.5f);
    changed();
}

float UiModel::stageValue(Stage s) const {
    dsp::ChainParams copy = params_;
    return stageField(copy, s);
}

void UiModel::setStageValue(Stage s, float value) {
    stageField(params_, s) = value;
    changed();
}

void UiModel::stepStage(Stage s, int steps, bool fine) {
    const StageStep st = stepOf(s);
    setStageValue(s, stageValue(s) + float(steps) * (fine ? st.fine : st.coarse));
}

void UiModel::resetStage(Stage s) {
    dsp::ChainParams voice = voices_[voice_].params;
    setStageValue(s, stageField(voice, s));
}

void UiModel::toggleAB() {
    ab_ = !ab_;
    link_.setAB(ab_);
}

void UiModel::togglePower() {
    params_.enabled = !params_.enabled;
    changed();
}

void UiModel::changed() {
    params_ = dsp::clamp(params_);
    linkDirty_ = fileDirty_ = true;
    lastChange_ = now_;
}

void UiModel::tick(double nowSec) {
    now_ = nowSec;
    if (linkDirty_ && now_ - lastPush_ >= kLinkIntervalSec - 1e-9) {
        link_.pushParams(params_);
        lastPush_ = now_;
        linkDirty_ = false;
    }
    if (fileDirty_ && now_ - lastChange_ >= kSaveDelaySec - 1e-9) {
        if (writeMicFile())
            fileDirty_ = false;
        else
            lastChange_ = now_;  // retry after another delay
    }
}

void UiModel::flush() {
    if (fileDirty_ && writeMicFile()) fileDirty_ = false;
}

bool UiModel::writeMicFile() {
    const std::wstring path = sys::micFileUnder(dataDir_, mic_);
    if (path.empty()) {
        saveError_ = ERROR_INVALID_NAME;
        return false;
    }
    common::MicMeta meta{};
    const size_t n = std::min(mic_.size(), std::size(meta.endpointId) - 1);
    std::memcpy(meta.endpointId, mic_.data(), n * sizeof(wchar_t));
    const std::string voice = utf8(voices_[voice_].name);
    std::memcpy(meta.voice, voice.data(), std::min(voice.size(), kMaxVoiceNameBytes));
    std::string text;
    try {
        text = common::toText(params_, meta);
    } catch (const std::bad_alloc&) {
        saveError_ = ERROR_NOT_ENOUGH_MEMORY;
        return false;
    }
    saveError_ = replaceFile(path, text);
    return saveError_ == ERROR_SUCCESS;
}

}  // namespace om::ui
