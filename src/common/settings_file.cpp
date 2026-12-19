#include "common/settings_file.h"

#include <charconv>
#include <cstdint>
#include <iterator>
#include <system_error>

namespace om::common {

static_assert(sizeof(wchar_t) == 2, "MicMeta::endpointId is UTF-16");

namespace {

using dsp::BandParams;
using dsp::BandType;
using dsp::ChainParams;

constexpr int kFormat = 1;

// Index = BandType value.
constexpr std::string_view kBandTypeNames[] = {"off", "bell", "low_shelf", "high_shelf", "low_cut", "high_cut"};
static_assert(std::size(kBandTypeNames) == static_cast<size_t>(BandType::HighCut) + 1);

struct FloatKey {
    std::string_view key;
    float ChainParams::*field;
};

// Written in this order: rumble.hz and rumble.slope, then kPreBandKeys, the bands, kPostBandKeys.
constexpr FloatKey kPreBandKeys[] = {
    {"gate.thresh_db", &ChainParams::gateThreshDb},
    {"gate.range_db", &ChainParams::gateRangeDb},
};
constexpr FloatKey kPostBandKeys[] = {
    {"deesser.freq_hz", &ChainParams::essFreqHz},     {"deesser.thresh_db", &ChainParams::essThreshDb},
    {"comp.thresh_db", &ChainParams::compThreshDb},   {"comp.ratio", &ChainParams::compRatio},
    {"comp.attack_ms", &ChainParams::compAttackMs},   {"comp.release_ms", &ChainParams::compReleaseMs},
    {"limiter.ceiling_db", &ChainParams::limCeilingDb}, {"output.gain_db", &ChainParams::outGainDb},
};

struct BandFloatKey {
    std::string_view key;
    float BandParams::*field;
};
constexpr BandFloatKey kBandFloatKeys[] = {
    {"freq_hz", &BandParams::freqHz},
    {"gain_db", &BandParams::gainDb},
    {"q", &BandParams::q},
};

// ---- UTF-8 ----

// Strict decoder: rejects overlong forms, surrogates, values above U+10FFFF and truncated
// sequences. On success advances i past the sequence.
bool decodeUtf8(std::string_view s, size_t& i, char32_t& cp) {
    const auto b0 = static_cast<unsigned char>(s[i]);
    if (b0 < 0x80) {
        cp = b0;
        ++i;
        return true;
    }
    size_t len;
    char32_t min;
    if ((b0 & 0xE0) == 0xC0) {
        len = 2, min = 0x80, cp = b0 & 0x1Fu;
    } else if ((b0 & 0xF0) == 0xE0) {
        len = 3, min = 0x800, cp = b0 & 0x0Fu;
    } else if ((b0 & 0xF8) == 0xF0) {
        len = 4, min = 0x10000, cp = b0 & 0x07u;
    } else {
        return false;
    }
    if (s.size() - i < len) return false;
    for (size_t k = 1; k < len; ++k) {
        const auto b = static_cast<unsigned char>(s[i + k]);
        if ((b & 0xC0) != 0x80) return false;
        cp = (cp << 6) | (b & 0x3Fu);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
    i += len;
    return true;
}

bool isControl(char32_t cp) { return cp < 0x20 || cp == 0x7F; }

void appendUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

// Copies valid, printable UTF-8 from a possibly unterminated array; anything else becomes '?'
// so the written line always parses back.
void appendSanitised(std::string& out, const char* s, size_t capacity) {
    size_t n = 0;
    while (n < capacity && s[n] != '\0') ++n;
    const std::string_view v(s, n);
    for (size_t i = 0; i < n;) {
        const size_t start = i;
        char32_t cp;
        if (decodeUtf8(v, i, cp) && !isControl(cp)) {
            out.append(v.substr(start, i - start));
        } else {
            out += '?';
            i = start + 1;
        }
    }
}

void appendSanitised(std::string& out, const wchar_t* s, size_t capacity) {
    size_t n = 0;
    while (n < capacity && s[n] != L'\0') ++n;
    for (size_t i = 0; i < n; ++i) {
        char32_t cp = static_cast<char16_t>(s[i]);
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (static_cast<char16_t>(s[i + 1]) - 0xDC00);
            ++i;
        } else if (cp >= 0xD800 && cp <= 0xDFFF) {
            cp = 0xFFFD;
        }
        appendUtf8(out, isControl(cp) ? U'?' : cp);
    }
}

// Validates the whole value, then copies as many whole characters as fit before the NUL.
// The destination must be zero-filled.
template <size_t N>
bool copyUtf8(std::string_view v, char (&dst)[N]) {
    size_t i = 0, kept = 0;
    while (i < v.size()) {
        char32_t cp;
        if (!decodeUtf8(v, i, cp) || isControl(cp)) return false;
        if (i <= N - 1) kept = i;  // i only grows, so the first character that does not fit ends the copy
    }
    for (size_t k = 0; k < kept; ++k) dst[k] = v[k];
    return true;
}

template <size_t N>
bool copyUtf16(std::string_view v, wchar_t (&dst)[N]) {
    size_t i = 0, used = 0;
    bool full = false;
    while (i < v.size()) {
        char32_t cp;
        if (!decodeUtf8(v, i, cp) || isControl(cp)) return false;
        const size_t units = cp > 0xFFFF ? 2 : 1;
        if (full || used + units > N - 1) {
            full = true;  // a surrogate pair is never split
            continue;
        }
        if (units == 2) {
            dst[used++] = static_cast<wchar_t>(0xD800 + ((cp - 0x10000) >> 10));
            dst[used++] = static_cast<wchar_t>(0xDC00 + ((cp - 0x10000) & 0x3FF));
        } else {
            dst[used++] = static_cast<wchar_t>(cp);
        }
    }
    return true;
}

// ---- numbers ----

// from_chars: no locale, no exceptions, and the whole value must be consumed.
bool parseFloat(std::string_view v, float& out) {
    float f = 0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), f);
    if (ec != std::errc{} || end != v.data() + v.size() || v.empty()) return false;
    if (!(f - f == 0.0f)) return false;  // NaN or infinity
    out = f;
    return true;
}

bool parseInt(std::string_view v, int& out) {
    int n = 0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
    if (ec != std::errc{} || end != v.data() + v.size() || v.empty()) return false;
    out = n;
    return true;
}

void appendFloat(std::string& out, std::string_view key, float v) {
    char buf[32];
    const auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), v);  // shortest exact round trip
    out.append(key).append(" = ");
    out.append(buf, ec == std::errc{} ? end : buf);
    out += '\n';
}

void appendInt(std::string& out, std::string_view key, int v) {
    char buf[16];
    const auto [end, ec] = std::to_chars(buf, buf + sizeof(buf), v);
    out.append(key).append(" = ");
    out.append(buf, ec == std::errc{} ? end : buf);
    out += '\n';
}

// ---- lines ----

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

// "bandN.<field>" with N in 1..8: returns the band index and the field name.
bool splitBandKey(std::string_view key, int& band, std::string_view& field) {
    constexpr std::string_view kPrefix = "band";
    if (key.size() < kPrefix.size() + 3 || key.substr(0, kPrefix.size()) != kPrefix) return false;
    const char digit = key[kPrefix.size()];
    if (digit < '1' || digit > '8' || key[kPrefix.size() + 1] != '.') return false;
    band = digit - '1';
    field = key.substr(kPrefix.size() + 2);
    return true;
}

bool applyBandKey(BandParams& b, std::string_view field, std::string_view value) {
    if (field == "type") {
        for (size_t t = 0; t < std::size(kBandTypeNames); ++t) {
            if (value == kBandTypeNames[t]) {
                b.type = static_cast<BandType>(t);
                return true;
            }
        }
        return false;
    }
    if (field == "label") {
        char label[sizeof(b.label)] = {};
        if (!copyUtf8(value, label)) return false;
        for (size_t k = 0; k < sizeof(label); ++k) b.label[k] = label[k];
        return true;
    }
    for (const BandFloatKey& k : kBandFloatKeys) {
        if (field == k.key) return parseFloat(value, b.*k.field);
    }
    return true;  // a band field from a newer format
}

// False when a known key has a bad value; unknown keys are accepted and ignored.
bool applyKey(std::string_view key, std::string_view value, ChainParams& p, MicMeta& m) {
    if (key == "format") return false;  // only allowed as the first key
    if (key == "endpoint") {
        MicMeta fresh{};
        if (!copyUtf16(value, fresh.endpointId)) return false;
        for (size_t k = 0; k < std::size(m.endpointId); ++k) m.endpointId[k] = fresh.endpointId[k];
        return true;
    }
    if (key == "voice") {
        char voice[sizeof(m.voice)] = {};
        if (!copyUtf8(value, voice)) return false;
        for (size_t k = 0; k < sizeof(voice); ++k) m.voice[k] = voice[k];
        return true;
    }
    if (key == "enabled") {
        int v;
        if (!parseInt(value, v) || (v != 0 && v != 1)) return false;
        p.enabled = v == 1;
        return true;
    }
    if (key == "rumble.slope") {
        int v;
        if (!parseInt(value, v)) return false;
        // clamp() then snaps it to 12 or 24.
        p.rumbleSlope = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
        return true;
    }
    if (key == "rumble.hz") return parseFloat(value, p.rumbleHz);
    for (const FloatKey& k : kPreBandKeys) {
        if (key == k.key) return parseFloat(value, p.*k.field);
    }
    for (const FloatKey& k : kPostBandKeys) {
        if (key == k.key) return parseFloat(value, p.*k.field);
    }
    int band;
    std::string_view field;
    if (splitBandKey(key, band, field)) return applyBandKey(p.bands[band], field, value);
    return true;
}

}  // namespace

std::string toText(const ChainParams& in, const MicMeta& meta) {
    // Written as clamp() makes them: NaN and infinities (which fromText rejects) become the legal
    // values the DSP would run with anyway, so the output always parses.
    const ChainParams p = dsp::clamp(in);
    std::string out;
    out += "# OpenMic voice settings. Unknown keys are ignored; missing keys take their defaults.\n";
    appendInt(out, "format", kFormat);
    out += "endpoint = ";
    appendSanitised(out, meta.endpointId, std::size(meta.endpointId));
    out += "\nvoice = ";
    appendSanitised(out, meta.voice, sizeof(meta.voice));
    out += '\n';
    appendInt(out, "enabled", p.enabled ? 1 : 0);
    appendFloat(out, "rumble.hz", p.rumbleHz);
    appendInt(out, "rumble.slope", p.rumbleSlope);
    for (const FloatKey& k : kPreBandKeys) appendFloat(out, k.key, p.*k.field);
    for (int i = 0; i < 8; ++i) {
        const BandParams& b = p.bands[i];
        const std::string prefix = "band" + std::to_string(i + 1) + ".";
        out.append(prefix).append("type = ").append(kBandTypeNames[static_cast<size_t>(b.type)]);
        out += '\n';
        for (const BandFloatKey& k : kBandFloatKeys) appendFloat(out, prefix + std::string(k.key), b.*k.field);
        out.append(prefix).append("label = ");
        appendSanitised(out, b.label, sizeof(b.label));
        out += '\n';
    }
    for (const FloatKey& k : kPostBandKeys) appendFloat(out, k.key, p.*k.field);
    return out;
}

bool fromText(std::string_view text, ChainParams& out, MicMeta& meta) noexcept {
    if (text.size() > kMaxSettingsBytes) return false;
    constexpr std::string_view kBom = "\xEF\xBB\xBF";
    if (text.substr(0, kBom.size()) == kBom) text.remove_prefix(kBom.size());
    // Binary noise fails here; tabs and line endings are the only control bytes a text file needs.
    for (const char c : text) {
        const auto b = static_cast<unsigned char>(c);
        if ((b < 0x20 && b != '\t' && b != '\r' && b != '\n') || b == 0x7F) return false;
    }

    ChainParams p{};
    MicMeta m{};
    bool sawFormat = false;
    while (!text.empty()) {
        const size_t nl = text.find('\n');
        std::string_view line = text.substr(0, nl);
        text.remove_prefix(nl == std::string_view::npos ? text.size() : nl + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        line = trim(line);
        if (line.empty() || line.front() == '#') continue;

        const size_t eq = line.find('=');
        if (eq == std::string_view::npos) return false;
        const std::string_view key = trim(line.substr(0, eq));
        const std::string_view value = trim(line.substr(eq + 1));
        if (key.empty()) return false;
        if (!sawFormat) {
            int format;
            if (key != "format" || !parseInt(value, format) || format != kFormat) return false;
            sawFormat = true;
            continue;
        }
        if (!applyKey(key, value, p, m)) return false;
    }
    if (!sawFormat) return false;
    out = dsp::clamp(p);
    meta = m;
    return true;
}

}  // namespace om::common
