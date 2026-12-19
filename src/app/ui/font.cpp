#include "app/ui/font.h"

namespace om::ui {

namespace detail {
extern const unsigned char kCommissionerData[];
extern const std::size_t kCommissionerSize;
}  // namespace detail

using Microsoft::WRL::ComPtr;

std::span<const unsigned char> commissionerFont() {
    return {detail::kCommissionerData, detail::kCommissionerSize};
}

FontCollection::~FontCollection() { reset(); }

void FontCollection::reset() noexcept {
    fontSet_.Reset();
    collection_.Reset();
    if (loader_ && factory_) factory_->UnregisterFontFileLoader(loader_.Get());
    loader_.Reset();
    factory_.Reset();
}

HRESULT FontCollection::create(IDWriteFactory6* factory) {
    reset();
    if (!factory) return E_POINTER;
    const auto bytes = commissionerFont();

    ComPtr<IDWriteInMemoryFontFileLoader> loader;
    HRESULT hr = factory->CreateInMemoryFontFileLoader(&loader);
    if (FAILED(hr)) return hr;
    hr = factory->RegisterFontFileLoader(loader.Get());
    if (FAILED(hr)) return hr;
    factory_ = factory;
    loader_ = loader;

    // No owner object: DirectWrite keeps its own copy, so the reference never points into memory
    // whose lifetime it cannot see.
    ComPtr<IDWriteFontFile> file;
    hr = loader->CreateInMemoryFontFileReference(factory, bytes.data(), UINT32(bytes.size()), nullptr, &file);
    ComPtr<IDWriteFontSetBuilder2> builder;
    if (SUCCEEDED(hr)) hr = factory->CreateFontSetBuilder(&builder);
    // AddFontFile registers every named instance of the variable font, so the typographic family
    // model can match any wght/FLAR/VOLM combination asked for later.
    if (SUCCEEDED(hr)) hr = builder->AddFontFile(file.Get());
    ComPtr<IDWriteFontSet> set;
    if (SUCCEEDED(hr)) hr = builder->CreateFontSet(&set);
    ComPtr<IDWriteFontCollection2> collection;
    if (SUCCEEDED(hr)) hr = factory->CreateFontCollectionFromFontSet(set.Get(), DWRITE_FONT_FAMILY_MODEL_TYPOGRAPHIC, &collection);
    ComPtr<IDWriteFontSet1> set1;
    if (SUCCEEDED(hr)) hr = collection->GetFontSet(&set1);
    if (SUCCEEDED(hr)) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        hr = collection->FindFamilyName(kFontFamily, &index, &exists);
        if (SUCCEEDED(hr) && (!exists || collection->GetFontFamilyCount() != 1 || set1->GetFontCount() == 0))
            hr = DWRITE_E_NOFONT;
    }
    if (FAILED(hr)) {
        reset();
        return hr;
    }
    collection_ = collection;
    fontSet_ = set1;
    return S_OK;
}

}  // namespace om::ui
