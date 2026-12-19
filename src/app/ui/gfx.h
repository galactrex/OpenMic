#pragma once
// Graphics core: a D3D11 device (hardware, WARP when no GPU device can be made), a DXGI flip-model
// swap chain on the window, a Direct2D device context drawing in DIPs, and one DirectWrite text
// format per concept B text style, all from the embedded Commissioner.
//
// Frame: if (ready()) { dc()->BeginDraw(); draw...; present(); }. present() ends the draw and shows
// the frame; when the device is lost it rebuilds everything (handleDeviceLost) and invalidates the
// window so the next WM_PAINT draws again on the new device.
//
// Offscreen (initOffscreen): the same device context, formats and drawing code with no window and
// no swap chain; the frame goes into a bitmap of a fixed pixel size, and present() only ends the
// draw. readPixels() then copies it to memory (used to render stills without a window). Text is
// grayscale antialiased in both modes, with Direct2D's default rendering parameters: gamma and
// enhanced contrast come from the system's text settings, which differ between machines and can
// be tuned per monitor. A still therefore shows this machine's text, not every display's.
//
// Failure contract (nothing throws): when init() or a device rebuild (inside present(), resize()
// or a direct handleDeviceLost() call) fails, every device object is released, dc() returns
// nullptr, ready() is false and deviceError() holds the HRESULT that stopped it. A present() with
// no device records that error in lastPresentResult() and draws nothing. The caller shows the
// failure or retries handleDeviceLost() later (for example on the next WM_PAINT); text formats
// stay usable either way.
#include "app/ui/font.h"
#include "app/ui/text_style.h"
#include "app/ui/tokens.h"

#include <windows.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <dwrite_3.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace om::ui {

inline D2D1_COLOR_F color(std::uint32_t rgb, float alpha = 1.f) {
    return {((rgb >> 16) & 0xFF) / 255.f, ((rgb >> 8) & 0xFF) / 255.f, (rgb & 0xFF) / 255.f, alpha};
}

class Gfx {
public:
    Gfx();
    ~Gfx();
    Gfx(const Gfx&) = delete;
    Gfx& operator=(const Gfx&) = delete;

    // Creates the factories, the font collection, every text format and the device resources for
    // hwnd. Returns false (object left empty, deviceError() set) if any of them fails. Calling it
    // again first releases everything the previous call made.
    bool init(HWND hwnd);
    // Same as init() but draws into a wPx x hPx bitmap at dpi (96 = 1 DIP per pixel). Same failure
    // contract; a device loss rebuilds the bitmap (its pixels are then gone until redrawn).
    // forceWarp skips the hardware device and draws with the WARP software rasteriser, so a still
    // can be checked on the device a machine without a usable GPU would use.
    bool initOffscreen(UINT wPx, UINT hPx, float dpi, bool forceWarp = false);
    // w and h in physical pixels (the client area); dpi from GetDpiForWindow. A zero size (a
    // minimised window) keeps the current buffers. Does nothing offscreen: the bitmap's size and
    // DPI are fixed by initOffscreen().
    void resize(UINT w, UINT h, float dpi);

    ID2D1DeviceContext* dc() const { return dc_.Get(); }
    bool ready() const { return dc_ != nullptr; }
    HRESULT deviceError() const { return deviceError_; }
    IDWriteTextFormat3* text(TextStyle style) const;
    void present();
    // Drops every device-dependent object and makes them again on a fresh device, keeping size
    // and DPI. Text formats and the font survive: they do not belong to a device. False: see the
    // failure contract above.
    bool handleDeviceLost();
    // Offscreen only, after present(): the frame as top-down rows of BGRA bytes (alpha is 255
    // where the frame is opaque), stride = 4 * width. Fails with E_ILLEGAL_METHOD_CALL on a window
    // target or before init.
    HRESULT readPixels(std::vector<std::uint8_t>& bgra, UINT& width, UINT& height) const;

    // A layout for one run of text in a style, with the CSS details a text format cannot carry:
    // letter-spacing (trailing spacing on every character, as Chrome applies it). Figures are the
    // font's default (proportional, lining), as the approved concept shows them. sizeDip
    // overrides the style's size (0 keeps it). Returns nullptr
    // if any of those cannot be applied, rather than a layout that is quietly off the concept.
    Microsoft::WRL::ComPtr<IDWriteTextLayout4> layout(TextStyle style, std::wstring_view text, float maxWidth,
                                                       float maxHeight, float sizeDip = 0.f) const;
    // One shared brush, recoloured on every call; valid until the next call or device loss.
    ID2D1SolidColorBrush* brush(std::uint32_t rgb, float alpha = 1.f);

    IDWriteFactory6* dwrite() const { return dwrite_.Get(); }
    ID2D1Factory1* d2d() const { return d2d_.Get(); }
    bool usingWarp() const { return warp_; }
    // What the last present() got from EndDraw/Present; a failure other than device loss means
    // the frame was not shown (a drawing error such as an unbalanced BeginDraw).
    HRESULT lastPresentResult() const { return lastPresent_; }
    float dpi() const { return dpi_; }

private:
    bool finishInit();
    HRESULT createDeviceResources();
    HRESULT createTarget();
    HRESULT createOffscreenTarget();
    void releaseDeviceResources() noexcept;
    void reset() noexcept;

    HWND hwnd_ = nullptr;
    bool offscreen_ = false;
    bool forceWarp_ = false;
    UINT width_ = 0;
    UINT height_ = 0;
    float dpi_ = 96.f;
    bool warp_ = false;
    HRESULT lastPresent_ = S_OK;
    HRESULT deviceError_ = S_OK;

    Microsoft::WRL::ComPtr<ID2D1Factory1> d2d_;
    Microsoft::WRL::ComPtr<IDWriteFactory6> dwrite_;
    FontCollection fonts_;
    std::array<Microsoft::WRL::ComPtr<IDWriteTextFormat3>, kTextStyleCount> formats_;

    Microsoft::WRL::ComPtr<ID3D11Device> d3d_;
    Microsoft::WRL::ComPtr<IDXGISwapChain1> swapChain_;
    Microsoft::WRL::ComPtr<ID2D1Device> device_;
    Microsoft::WRL::ComPtr<ID2D1DeviceContext> dc_;
    Microsoft::WRL::ComPtr<ID2D1Bitmap1> target_;
    Microsoft::WRL::ComPtr<ID2D1SolidColorBrush> brush_;
};

}  // namespace om::ui
