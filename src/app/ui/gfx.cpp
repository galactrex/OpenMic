#include "app/ui/gfx.h"

#include <cstring>
#include <iterator>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

constexpr DWRITE_FONT_AXIS_TAG kFlar = DWRITE_MAKE_FONT_AXIS_TAG('F', 'L', 'A', 'R');
constexpr DWRITE_FONT_AXIS_TAG kVolm = DWRITE_MAKE_FONT_AXIS_TAG('V', 'O', 'L', 'M');

HRESULT createD3dDevice(D3D_DRIVER_TYPE type, ComPtr<ID3D11Device>& out) {
    // Direct2D only needs BGRA surfaces; 10_0 is the floor Direct2D 1.1 supports.
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                        D3D_FEATURE_LEVEL_10_0};
    return D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, UINT(std::size(levels)),
                             D3D11_SDK_VERSION, out.ReleaseAndGetAddressOf(), nullptr, nullptr);
}

}  // namespace

Gfx::Gfx() = default;

Gfx::~Gfx() { reset(); }

void Gfx::reset() noexcept {
    releaseDeviceResources();
    // Formats hold font files from the in-memory loader; they go before the loader is unregistered.
    for (auto& f : formats_) f.Reset();
    fonts_.reset();
    dwrite_.Reset();
    d2d_.Reset();
    hwnd_ = nullptr;
    offscreen_ = false;
    forceWarp_ = false;
    width_ = height_ = 0;
    dpi_ = 96.f;
    warp_ = false;
    deviceError_ = S_OK;
    lastPresent_ = S_OK;
}

bool Gfx::init(HWND hwnd) {
    // A second init starts from nothing, so no factory, loader or swap chain from the first survives.
    reset();
    if (!hwnd) {
        deviceError_ = E_INVALIDARG;
        return false;
    }
    hwnd_ = hwnd;
    const UINT dpi = GetDpiForWindow(hwnd);
    dpi_ = dpi ? float(dpi) : 96.f;
    return finishInit();
}

bool Gfx::initOffscreen(UINT wPx, UINT hPx, float dpi, bool forceWarp) {
    reset();
    if (wPx == 0 || hPx == 0 || !(dpi > 0.f)) {
        deviceError_ = E_INVALIDARG;
        return false;
    }
    offscreen_ = true;
    forceWarp_ = forceWarp;
    width_ = wPx;
    height_ = hPx;
    dpi_ = dpi;
    return finishInit();
}

bool Gfx::finishInit() {
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d_.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr))
        hr = DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory6),
                                 reinterpret_cast<IUnknown**>(dwrite_.ReleaseAndGetAddressOf()));
    if (SUCCEEDED(hr)) hr = fonts_.create(dwrite_.Get());

    for (int i = 0; SUCCEEDED(hr) && i < kTextStyleCount; ++i) {
        const TextSpec spec = textSpec(TextStyle(i));
        const DWRITE_FONT_AXIS_VALUE axes[] = {
            {DWRITE_FONT_AXIS_TAG_WEIGHT, spec.weight}, {kFlar, spec.flar}, {kVolm, spec.volm}};
        hr = dwrite_->CreateTextFormat(kFontFamily, fonts_.collection(), axes, UINT32(std::size(axes)), spec.size,
                                       L"en-us", formats_[i].ReleaseAndGetAddressOf());
        // Every concept B label is a single line (the preset names say white-space: nowrap).
        if (SUCCEEDED(hr)) hr = formats_[i]->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    if (SUCCEEDED(hr)) hr = createDeviceResources();
    if (FAILED(hr)) {
        reset();
        deviceError_ = hr;
        return false;
    }
    return true;
}

HRESULT Gfx::createDeviceResources() {
    warp_ = false;
    HRESULT hr = forceWarp_ ? E_FAIL : createD3dDevice(D3D_DRIVER_TYPE_HARDWARE, d3d_);
    if (FAILED(hr)) {
        hr = createD3dDevice(D3D_DRIVER_TYPE_WARP, d3d_);
        warp_ = SUCCEEDED(hr);
    }

    ComPtr<IDXGIDevice1> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (SUCCEEDED(hr)) hr = d3d_.As(&dxgiDevice);
    if (offscreen_) {
        if (SUCCEEDED(hr)) hr = d2d_->CreateDevice(dxgiDevice.Get(), device_.ReleaseAndGetAddressOf());
        if (SUCCEEDED(hr))
            hr = device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.ReleaseAndGetAddressOf());
        if (SUCCEEDED(hr)) {
            dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
            hr = dc_->CreateSolidColorBrush(color(kPearl), brush_.ReleaseAndGetAddressOf());
        }
        if (SUCCEEDED(hr)) hr = createOffscreenTarget();
        if (FAILED(hr)) releaseDeviceResources();
        deviceError_ = hr;
        return hr;
    }
    if (SUCCEEDED(hr)) hr = dxgiDevice->GetAdapter(&adapter);
    if (SUCCEEDED(hr)) hr = adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(factory.GetAddressOf()));

    if (SUCCEEDED(hr)) {
        DXGI_SWAP_CHAIN_DESC1 desc{};
        desc.Width = width_;  // 0 = take the window's client size
        desc.Height = height_;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.BufferCount = 2;
        // NONE keeps the old frame at 1:1 while a live resize outruns the renderer, instead of
        // stretching it; flip-discard is the flip model Windows 10+ composes without a copy.
        desc.Scaling = DXGI_SCALING_NONE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        hr = factory->CreateSwapChainForHwnd(d3d_.Get(), hwnd_, &desc, nullptr, nullptr,
                                             swapChain_.ReleaseAndGetAddressOf());
    }
    // Only stops DXGI from switching to exclusive fullscreen on Alt+Enter; failing it changes nothing else.
    if (SUCCEEDED(hr)) factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    if (SUCCEEDED(hr)) hr = d2d_->CreateDevice(dxgiDevice.Get(), device_.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr)) hr = device_->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, dc_.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr)) {
        // Grayscale like Chrome's text over the concept's gradients; ClearType needs an opaque,
        // known background under every glyph, which the voiceprint art does not give.
        dc_->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        hr = dc_->CreateSolidColorBrush(color(kPearl), brush_.ReleaseAndGetAddressOf());
    }
    if (SUCCEEDED(hr)) hr = createTarget();
    if (FAILED(hr)) releaseDeviceResources();
    deviceError_ = hr;
    return hr;
}

HRESULT Gfx::createTarget() {
    ComPtr<IDXGISurface> surface;
    HRESULT hr = swapChain_->GetBuffer(0, __uuidof(IDXGISurface), reinterpret_cast<void**>(surface.GetAddressOf()));
    if (SUCCEEDED(hr)) {
        D2D1_BITMAP_PROPERTIES1 props{};
        props.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE};
        props.dpiX = dpi_;
        props.dpiY = dpi_;
        props.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
        hr = dc_->CreateBitmapFromDxgiSurface(surface.Get(), &props, target_.ReleaseAndGetAddressOf());
    }
    if (SUCCEEDED(hr)) {
        dc_->SetTarget(target_.Get());
        dc_->SetDpi(dpi_, dpi_);
    }
    return hr;
}

HRESULT Gfx::createOffscreenTarget() {
    D2D1_BITMAP_PROPERTIES1 props{};
    props.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
    props.dpiX = dpi_;
    props.dpiY = dpi_;
    props.bitmapOptions = D2D1_BITMAP_OPTIONS_TARGET;
    HRESULT hr = dc_->CreateBitmap({width_, height_}, nullptr, 0, &props, target_.ReleaseAndGetAddressOf());
    if (SUCCEEDED(hr)) {
        dc_->SetTarget(target_.Get());
        dc_->SetDpi(dpi_, dpi_);
    }
    return hr;
}

HRESULT Gfx::readPixels(std::vector<std::uint8_t>& bgra, UINT& width, UINT& height) const {
    if (!offscreen_ || !dc_ || !target_) return E_ILLEGAL_METHOD_CALL;
    D2D1_BITMAP_PROPERTIES1 props{};
    props.pixelFormat = {DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED};
    props.dpiX = dpi_;
    props.dpiY = dpi_;
    props.bitmapOptions = D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW;
    ComPtr<ID2D1Bitmap1> staging;
    HRESULT hr = dc_->CreateBitmap({width_, height_}, nullptr, 0, &props, &staging);
    if (SUCCEEDED(hr)) hr = staging->CopyFromBitmap(nullptr, target_.Get(), nullptr);
    D2D1_MAPPED_RECT mapped{};
    if (SUCCEEDED(hr)) hr = staging->Map(D2D1_MAP_OPTIONS_READ, &mapped);
    if (FAILED(hr)) return hr;
    const UINT stride = width_ * 4;
    bgra.resize(std::size_t(stride) * height_);
    for (UINT y = 0; y < height_; ++y)
        std::memcpy(bgra.data() + std::size_t(y) * stride, mapped.bits + std::size_t(y) * mapped.pitch, stride);
    staging->Unmap();
    width = width_;
    height = height_;
    return S_OK;
}

void Gfx::releaseDeviceResources() noexcept {
    if (dc_) dc_->SetTarget(nullptr);
    brush_.Reset();
    target_.Reset();
    dc_.Reset();
    device_.Reset();
    swapChain_.Reset();
    if (d3d_) {
        // D3D destroys a swap chain lazily; without this a new flip-model swap chain on the same
        // HWND can fail with E_ACCESSDENIED because the old one still holds the window.
        ComPtr<ID3D11DeviceContext> immediate;
        d3d_->GetImmediateContext(&immediate);
        if (immediate) {
            immediate->ClearState();
            immediate->Flush();
        }
    }
    d3d_.Reset();
}

void Gfx::resize(UINT w, UINT h, float dpi) {
    if (offscreen_) return;
    if (dpi > 0.f) dpi_ = dpi;
    if (!swapChain_ || !dc_) return;
    if (w == 0 || h == 0) {
        dc_->SetDpi(dpi_, dpi_);
        return;
    }
    width_ = w;
    height_ = h;
    // ResizeBuffers fails while any reference to a back buffer is alive.
    dc_->SetTarget(nullptr);
    target_.Reset();
    HRESULT hr = swapChain_->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    if (SUCCEEDED(hr)) hr = createTarget();
    // Any failure here leaves no usable target, so treat it like a lost device and rebuild.
    if (FAILED(hr)) {
        deviceError_ = hr;
        handleDeviceLost();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

IDWriteTextFormat3* Gfx::text(TextStyle style) const {
    const int i = int(style);
    return i >= 0 && i < kTextStyleCount ? formats_[i].Get() : nullptr;
}

ComPtr<IDWriteTextLayout4> Gfx::layout(TextStyle style, std::wstring_view text, float maxWidth, float maxHeight,
                                       float sizeDip) const {
    IDWriteTextFormat3* format = this->text(style);
    if (!format || !dwrite_) return nullptr;
    ComPtr<IDWriteTextLayout> base;
    ComPtr<IDWriteTextLayout4> out;
    HRESULT hr = dwrite_->CreateTextLayout(text.data(), UINT32(text.size()), format, maxWidth, maxHeight, &base);
    if (SUCCEEDED(hr)) hr = base.As(&out);
    const TextSpec spec = textSpec(style);
    const DWRITE_TEXT_RANGE all{0, UINT32(text.size())};
    const float size = sizeDip > 0.f ? sizeDip : spec.size;
    if (SUCCEEDED(hr) && sizeDip > 0.f) hr = out->SetFontSize(size, all);
    if (SUCCEEDED(hr) && spec.trackingEm != 0.f) hr = out->SetCharacterSpacing(0.f, spec.trackingEm * size, 0.f, all);
    if (SUCCEEDED(hr) && spec.tabular) {
        ComPtr<IDWriteTypography> figures;
        hr = dwrite_->CreateTypography(&figures);
        if (SUCCEEDED(hr)) hr = figures->AddFontFeature({DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1});
        if (SUCCEEDED(hr)) hr = out->SetTypography(figures.Get(), all);
    }
    // A layout missing its spacing or figures would draw text that is subtly off the concept;
    // no layout at all is the visible failure.
    return SUCCEEDED(hr) ? out : nullptr;
}

ID2D1SolidColorBrush* Gfx::brush(std::uint32_t rgb, float alpha) {
    if (brush_) brush_->SetColor(color(rgb, alpha));
    return brush_.Get();
}

void Gfx::present() {
    if (offscreen_ && dc_) {
        lastPresent_ = dc_->EndDraw();
        if (lastPresent_ == D2DERR_RECREATE_TARGET) handleDeviceLost();
        return;
    }
    if (!dc_ || !swapChain_) {
        lastPresent_ = FAILED(deviceError_) ? deviceError_ : E_ILLEGAL_METHOD_CALL;
        return;
    }
    HRESULT hr = dc_->EndDraw();
    if (SUCCEEDED(hr)) hr = swapChain_->Present(1, 0);
    lastPresent_ = hr;
    // EndDraw reports a lost device as D2DERR_RECREATE_TARGET; Present as removed or reset.
    if (hr == D2DERR_RECREATE_TARGET || hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        handleDeviceLost();
        InvalidateRect(hwnd_, nullptr, FALSE);
    }
}

bool Gfx::handleDeviceLost() {
    if ((!hwnd_ && !offscreen_) || !d2d_) {
        deviceError_ = E_ILLEGAL_METHOD_CALL;
        return false;
    }
    releaseDeviceResources();
    return SUCCEEDED(createDeviceResources());
}

}  // namespace om::ui
