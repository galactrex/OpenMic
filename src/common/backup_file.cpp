#include "common/backup_file.h"

#include "common/ids.h"

#include <cstring>
#include <new>

namespace om::common {

namespace {

constexpr int kFormat = 1;
constexpr std::string_view kAbsent = "absent";
constexpr char kHexDigits[] = "0123456789ABCDEF";

bool isHex(wchar_t c) { return (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') || (c >= L'A' && c <= L'F'); }

int hexValue(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

wchar_t upper(wchar_t c) { return c >= L'a' && c <= L'z' ? static_cast<wchar_t>(c - L'a' + L'A') : c; }

// "{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}"
bool isBracedGuid(std::wstring_view g) {
    if (g.size() != 38 || g.front() != L'{' || g.back() != L'}') return false;
    for (size_t i = 1; i < 37; ++i) {
        const bool dash = i == 9 || i == 14 || i == 19 || i == 24;
        if (dash ? g[i] != L'-' : !isHex(g[i])) return false;
    }
    return true;
}

// Canonical decimal: no sign, no leading zero, fits in 32 bits.
bool parseU32(std::string_view v, uint32_t& out) {
    if (v.empty() || v.size() > 10 || (v.size() > 1 && v[0] == '0')) return false;
    uint64_t n = 0;
    for (const char c : v) {
        if (c < '0' || c > '9') return false;
        n = n * 10 + static_cast<unsigned>(c - '0');
    }
    if (n > 0xFFFFFFFFull) return false;
    out = static_cast<uint32_t>(n);
    return true;
}

bool parseU32(std::wstring_view v, uint32_t& out) {
    std::string narrow;
    for (const wchar_t c : v) {
        if (c > 0x7F) return false;
        narrow += static_cast<char>(c);
    }
    return parseU32(narrow, out);
}

// "{fmtid},pid": the only shape an FxProperties value name OpenMic touches can take.
bool isValueName(std::wstring_view n) {
    if (n.size() < 40 || n[38] != L',') return false;
    uint32_t pid;
    return isBracedGuid(n.substr(0, 38)) && parseU32(n.substr(39), pid);
}

bool sameNoCase(std::wstring_view a, std::wstring_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (upper(a[i]) != upper(b[i])) return false;
    return true;
}

// Both names are validated ASCII, so widening and narrowing are byte for byte.
std::wstring widen(std::string_view s) { return std::wstring(s.begin(), s.end()); }

bool asciiKey(std::string_view s) {
    for (const char c : s)
        if (static_cast<unsigned char>(c) > 0x7F) return false;
    return true;
}

std::string_view trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t')) s.remove_suffix(1);
    return s;
}

bool parseHex(std::string_view hex, std::vector<uint8_t>& out) {
    if (hex.size() % 2 != 0 || hex.size() / 2 > kMaxBackupValueBytes) return false;
    out.resize(hex.size() / 2);
    for (size_t i = 0; i < out.size(); ++i) {
        const int hi = hexValue(static_cast<unsigned char>(hex[2 * i]));
        const int lo = hexValue(static_cast<unsigned char>(hex[2 * i + 1]));
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>(hi * 16 + lo);
    }
    return true;
}

// "absent" or "<type> <hex>".
bool parseValue(std::string_view v, BackupValue& out) {
    if (v == kAbsent) {
        out.present = false;
        out.type = 0;
        out.data.clear();
        return true;
    }
    const size_t sp = v.find(' ');
    if (!parseU32(v.substr(0, sp), out.type)) return false;
    out.present = true;
    out.data.clear();
    return sp == std::string_view::npos || parseHex(v.substr(sp + 1), out.data);
}

bool validBackup(const Backup& b) {
    if (!isBracedGuid(b.endpointGuid) || b.values.size() > kMaxBackupValues) return false;
    for (size_t i = 0; i < b.values.size(); ++i) {
        const BackupValue& v = b.values[i];
        if (!isValueName(v.name) || v.data.size() > kMaxBackupValueBytes) return false;
        if (!v.present && (v.type != 0 || !v.data.empty())) return false;
        for (size_t k = 0; k < i; ++k)
            if (sameNoCase(b.values[k].name, v.name)) return false;
    }
    return true;
}

const BackupValue* find(const Backup& b, std::wstring_view name) {
    for (const BackupValue& v : b.values)
        if (sameNoCase(v.name, name)) return &v;
    return nullptr;
}

bool sameGuid(const GUID& a, const GUID& b) { return std::memcmp(&a, &b, sizeof(GUID)) == 0; }

std::optional<GUID> originalIn(const Backup& b, std::wstring_view name) {
    const BackupValue* v = find(b, name);
    if (!v || !v->present || v->type != kRegSz || v->data.size() % 2 != 0) return std::nullopt;
    std::wstring s;
    for (size_t i = 0; i < v->data.size(); i += 2)
        s += static_cast<wchar_t>(v->data[i] | (v->data[i + 1] << 8));
    while (!s.empty() && s.back() == L'\0') s.pop_back();
    if (!isBracedGuid(s)) return std::nullopt;

    // {Data1-Data2-Data3-Data4[0..1]-Data4[2..7]}
    auto hexAt = [&](size_t pos, size_t digits) {
        uint32_t n = 0;
        for (size_t k = 0; k < digits; ++k) n = n * 16 + static_cast<uint32_t>(hexValue(s[pos + k]));
        return n;
    };
    GUID g{};
    g.Data1 = hexAt(1, 8);
    g.Data2 = static_cast<unsigned short>(hexAt(10, 4));
    g.Data3 = static_cast<unsigned short>(hexAt(15, 4));
    constexpr size_t kData4At[] = {20, 22, 25, 27, 29, 31, 33, 35};
    for (size_t k = 0; k < 8; ++k) g.Data4[k] = static_cast<unsigned char>(hexAt(kData4At[k], 2));

    if (sameGuid(g, GUID{}) || sameGuid(g, CLSID_OpenMicLfx) || sameGuid(g, CLSID_OpenMicSfx)) return std::nullopt;
    return g;
}

bool fromTextImpl(std::string_view text, Backup& out) {
    if (text.size() > kMaxBackupBytes) return false;
    constexpr std::string_view kBom = "\xEF\xBB\xBF";
    if (text.substr(0, kBom.size()) == kBom) text.remove_prefix(kBom.size());
    for (const char c : text) {
        const auto b = static_cast<unsigned char>(c);
        if ((b < 0x20 && b != '\t' && b != '\r' && b != '\n') || b == 0x7F) return false;
    }

    Backup parsed;
    bool sawFormat = false, sawEndpoint = false, sawFxKey = false;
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
        if (!asciiKey(key) || !asciiKey(value)) return false;
        if (!sawFormat) {
            uint32_t format;
            if (key != "format" || !parseU32(value, format) || format != kFormat) return false;
            sawFormat = true;
            continue;
        }
        if (key == "endpoint") {
            if (sawEndpoint) return false;
            parsed.endpointGuid = widen(value);
            if (!isBracedGuid(parsed.endpointGuid)) return false;
            sawEndpoint = true;
            continue;
        }
        if (key == "fxproperties") {
            if (sawFxKey || value != kAbsent) return false;
            parsed.fxKeyAbsent = true;
            sawFxKey = true;
            continue;
        }
        BackupValue v;
        v.name = widen(key);
        if (!isValueName(v.name) || find(parsed, v.name) != nullptr) return false;
        if (parsed.values.size() == kMaxBackupValues) return false;
        if (!parseValue(value, v)) return false;
        parsed.values.push_back(std::move(v));
    }
    if (!sawFormat || !sawEndpoint) return false;
    out = std::move(parsed);
    return true;
}

}  // namespace

bool backupToText(const Backup& b, std::string& out) {
    if (!validBackup(b)) return false;
    std::string s =
        "# OpenMic backup: the FxProperties values OpenMic changed on this mic, as they were before.\n"
        "# Written by the installer and used to restore them. Do not edit.\n";
    s += "format = " + std::to_string(kFormat) + "\n";
    s += "endpoint = ";
    for (const wchar_t c : b.endpointGuid) s += static_cast<char>(c);
    s += '\n';
    if (b.fxKeyAbsent) s += "fxproperties = absent\n";
    for (const BackupValue& v : b.values) {
        for (const wchar_t c : v.name) s += static_cast<char>(c);
        s += " = ";
        if (!v.present) {
            s += kAbsent;
        } else {
            s += std::to_string(v.type);
            if (!v.data.empty()) {
                s += ' ';
                for (const uint8_t byte : v.data) {
                    s += kHexDigits[byte >> 4];
                    s += kHexDigits[byte & 0x0F];
                }
            }
        }
        s += '\n';
    }
    if (s.size() > kMaxBackupBytes) return false;
    out = std::move(s);
    return true;
}

bool backupFromText(std::string_view text, Backup& out) noexcept {
    try {
        return fromTextImpl(text, out);
    } catch (const std::bad_alloc&) {
        return false;  // out is only assigned at the very end, so it is still untouched
    }
}

std::optional<GUID> originalLfx(const Backup& b) { return originalIn(b, kFxLfxValueName); }
std::optional<GUID> originalSfx(const Backup& b) { return originalIn(b, kFxSfxValueName); }

}  // namespace om::common
