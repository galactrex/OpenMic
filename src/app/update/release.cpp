#include "app/update/release.h"

#include <windows.h>

#include <bcrypt.h>

#include <algorithm>
#include <charconv>
#include <cstring>

namespace om::update {

namespace {

constexpr std::int64_t kDaySec = 24 * 60 * 60;

// The next line of text, which must start with key and end in LF; empty view and false otherwise.
bool takeLine(std::string_view& text, std::string_view key, std::string_view& value) {
    if (!text.starts_with(key)) return false;
    const size_t end = text.find('\n');
    if (end == std::string_view::npos) return false;
    value = text.substr(key.size(), end - key.size());
    text.remove_prefix(end + 1);
    return true;
}

// A whole decimal number without sign or leading zeros.
template <class T>
bool parseNumber(std::string_view s, T& out) {
    if (s.empty() || s.front() < '0' || s.front() > '9' || (s.size() > 1 && s.front() == '0')) return false;
    const auto r = std::from_chars(s.data(), s.data() + s.size(), out);
    return r.ec == std::errc{} && r.ptr == s.data() + s.size();
}

int nibble(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }

template <size_t N>
bool parseHex(std::string_view s, std::array<std::uint8_t, N>& out) {
    if (s.size() != 2 * N) return false;
    for (size_t i = 0; i < N; ++i) {
        const int hi = nibble(s[2 * i]), lo = nibble(s[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = std::uint8_t(hi << 4 | lo);
    }
    return true;
}

bool signedBy(const PublicKey& pub, const Hash& hash, std::array<std::uint8_t, 64>& signature) {
    struct {
        BCRYPT_ECCKEY_BLOB head;
        PublicKey point;
    } blob{{BCRYPT_ECDSA_PUBLIC_P256_MAGIC, 32}, pub};
    static_assert(sizeof blob == sizeof(BCRYPT_ECCKEY_BLOB) + sizeof(PublicKey));
    BCRYPT_KEY_HANDLE key = nullptr;
    if (!BCRYPT_SUCCESS(BCryptImportKeyPair(BCRYPT_ECDSA_P256_ALG_HANDLE, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                                            reinterpret_cast<PUCHAR>(&blob), sizeof blob, 0)))
        return false;
    Hash h = hash;
    const NTSTATUS st = BCryptVerifySignature(key, nullptr, h.data(), ULONG(h.size()), signature.data(),
                                              ULONG(signature.size()), 0);
    BCryptDestroyKey(key);
    return st == 0;
}

// The value of a prefs line, up to its line end; false when there is none.
bool prefsLine(std::string_view text, std::string_view key, std::string_view& value) {
    while (!text.empty()) {
        const size_t end = std::min(text.find_first_of("\r\n"), text.size());
        if (text.starts_with(key)) {
            value = text.substr(key.size(), end - key.size());
            return true;
        }
        text.remove_prefix(std::min(end + 1, text.size()));
    }
    return false;
}

}  // namespace

bool parseVersion(std::string_view text, Version& out) {
    Version v;
    unsigned* const parts[] = {&v.major, &v.minor, &v.patch};
    for (int i = 0; i < 3; ++i) {
        const size_t dot = i < 2 ? text.find('.') : text.size();
        if (dot == std::string_view::npos || dot > 5 || !parseNumber(text.substr(0, dot), *parts[i])) return false;
        text.remove_prefix(i < 2 ? dot + 1 : dot);
    }
    out = v;
    return true;
}

std::string versionText(const Version& v) {
    return std::to_string(v.major) + "." + std::to_string(v.minor) + "." + std::to_string(v.patch);
}

bool readRelease(std::string_view text, const PublicKey& key, Release& out) {
    if (text.size() > kMaxTextBytes || !hasKey(key)) return false;
    // The signature first: it covers everything above its own line.
    constexpr std::string_view kSignature = "\nsignature ";
    const size_t at = text.find(kSignature);
    if (at == std::string_view::npos) return false;
    std::string_view body = text.substr(0, at + 1), rest = text.substr(at + 1), value;
    std::array<std::uint8_t, 64> signature{};
    if (!takeLine(rest, kSignature.substr(1), value) || !rest.empty() || !parseHex(value, signature)) return false;
    Hash hash{};
    if (!sha256({reinterpret_cast<const std::uint8_t*>(body.data()), body.size()}, hash) || !signedBy(key, hash, signature))
        return false;

    Release r;
    if (!takeLine(body, "openmic-update ", value) || value != "1") return false;
    if (!takeLine(body, "version ", value) || !parseVersion(value, r.version)) return false;
    if (!takeLine(body, "size ", value) || !parseNumber(value, r.size) || r.size == 0 || r.size > kMaxExeBytes) return false;
    if (!takeLine(body, "sha256 ", value) || !parseHex(value, r.exe)) return false;
    if (!takeLine(body, "filter ", value) || !parseHex(value, r.filter) || !body.empty()) return false;
    out = r;
    return true;
}

bool sha256(std::span<const std::uint8_t> bytes, Hash& out) {
    if (bytes.size() > ULONG_MAX) return false;
    return BCRYPT_SUCCESS(BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, const_cast<PUCHAR>(bytes.data()),
                                     ULONG(bytes.size()), out.data(), ULONG(out.size())));
}

bool isExeOf(const Release& r, std::span<const std::uint8_t> bytes) {
    Hash h{};
    return r.size != 0 && bytes.size() == r.size && sha256(bytes, h) && h == r.exe;
}

bool hasKey(const PublicKey& key) {
    return std::any_of(key.begin(), key.end(), [](std::uint8_t b) { return b != 0; });
}

Prefs readPrefs(std::string_view text) {
    Prefs p;
    std::string_view value;
    if (prefsLine(text, "updates=", value)) p.on = value != "0";
    std::int64_t t = 0;
    if (prefsLine(text, "checked=", value) && parseNumber(value, t)) p.checked = t;
    return p;
}

std::string prefsText(const Prefs& p) {
    return std::string(p.on ? "updates=1\r\n" : "updates=0\r\n") + "checked=" + std::to_string(p.checked) + "\r\n";
}

bool checkDue(const Prefs& p, std::int64_t now) { return p.on && (p.checked > now || now - p.checked >= kDaySec); }

}  // namespace om::update
