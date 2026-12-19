#pragma once
// The embedded Commissioner font (third_party/commissioner, built by tools/fonts/prepare-font.py),
// loaded from memory into a private DirectWrite collection. Nothing is installed into Windows and
// no system font is ever looked up by name.
#include <windows.h>
#include <dwrite_3.h>
#include <wrl/client.h>

#include <cstddef>
#include <span>

namespace om::ui {

inline constexpr wchar_t kFontFamily[] = L"Commissioner";

// The .ttf bytes linked into the binary.
std::span<const unsigned char> commissionerFont();

// Owns the in-memory loader registration for as long as the collection is in use. DirectWrite
// requires the loader to stay registered while any font file made by it is alive, so destroy
// every text format and layout built from this collection before destroying it.
class FontCollection {
public:
    FontCollection() = default;
    ~FontCollection();
    FontCollection(const FontCollection&) = delete;
    FontCollection& operator=(const FontCollection&) = delete;

    // Fails (returns the HRESULT) when the factory cannot load the font or the font does not
    // come out as the single family kFontFamily.
    HRESULT create(IDWriteFactory6* factory);
    void reset() noexcept;

    IDWriteFontCollection2* collection() const { return collection_.Get(); }
    IDWriteFontSet1* fontSet() const { return fontSet_.Get(); }

private:
    Microsoft::WRL::ComPtr<IDWriteFactory6> factory_;
    Microsoft::WRL::ComPtr<IDWriteInMemoryFontFileLoader> loader_;
    Microsoft::WRL::ComPtr<IDWriteFontCollection2> collection_;
    Microsoft::WRL::ComPtr<IDWriteFontSet1> fontSet_;
};

}  // namespace om::ui
