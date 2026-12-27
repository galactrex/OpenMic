#include "app/ui/titlebar.h"
#include "app/ui/strings.h"

#include "app/ui/draw_util.h"
#include "app/ui/gfx.h"
#include "app/ui/layout.h"
#include "app/ui/marks.h"
#include "app/ui/tokens.h"

#include <dwmapi.h>
#include <shellapi.h>
#include <windowsx.h>

#include <algorithm>
#include <cmath>
#include <iterator>

namespace om::ui {

using Microsoft::WRL::ComPtr;

namespace {

// The concept has no hover or pressed caps; these follow the native caption (a tint on min/max,
// the system red on close) using the palette's own blues.
constexpr std::uint32_t kCapHover = kLine;
constexpr std::uint32_t kCapPressed = kKnobHi;
constexpr float kClosePressedAlpha = 0.9f;

constexpr float kMakerMark = 20.f, kMakerMarkAlpha = 0.86f;

// The Update button: a capsule as tall as the rail allows with 6 DIP above and below.
constexpr float kUpdateW = 72.f, kUpdateH = 22.f, kUpdateGap = kS3;

constexpr float kGlyph = 10.f;  // the caps' SVG viewBox and CSS size: 1 viewBox unit = 1 DIP

int resizeBandPx(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

float dipScale(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return (dpi ? dpi : 96) / 96.f;
}

UINT sysCommandFor(HWND hwnd, Cap cap) {
    switch (cap) {
        case Cap::Minimize: return SC_MINIMIZE;
        case Cap::Maximize: return IsZoomed(hwnd) ? SC_RESTORE : SC_MAXIMIZE;
        case Cap::Close: return SC_CLOSE;
        case Cap::None: break;
    }
    return 0;
}

// Edges of the window's monitor that hold an auto-hide taskbar (or other auto-hide app bar).
unsigned autoHideEdges(HWND hwnd) {
    MONITORINFO mi{sizeof mi};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    const struct {
        UINT edge;
        unsigned bit;
    } edges[] = {{ABE_LEFT, AutoHide::Left}, {ABE_TOP, AutoHide::Top}, {ABE_RIGHT, AutoHide::Right},
                 {ABE_BOTTOM, AutoHide::Bottom}};
    unsigned found = 0;
    for (const auto& e : edges) {
        APPBARDATA abd{sizeof abd};
        abd.uEdge = e.edge;
        abd.rc = mi.rcMonitor;
        if (SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &abd)) found |= e.bit;
    }
    return found;
}

void invalidateRail(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    rc.bottom = std::min<LONG>(rc.bottom, LONG(std::ceil(kRail * dipScale(hwnd))));
    InvalidateRect(hwnd, &rc, FALSE);
}

}  // namespace

TitleBarLayout titleBarLayout(float clientWidth, bool update) {
    TitleBarLayout l;
    l.rail = {0.f, 0.f, clientWidth, kRail};
    l.close = {clientWidth - kS8, 0.f, clientWidth, kRail};
    l.maximize = {l.close.left - kS8, 0.f, l.close.left, kRail};
    l.minimize = {l.maximize.left - kS8, 0.f, l.maximize.left, kRail};
    l.more = {l.minimize.left - kS8, 0.f, l.minimize.left, kRail};
    if (const float right = l.more.left - kUpdateGap; update && right - kUpdateW >= kS7)
        l.update = {right - kUpdateW, (kRail - kUpdateH) / 2.f, right, (kRail + kUpdateH) / 2.f};
    l.title = {kS7, 0.f, std::max(kS7, l.update.right > 0.f ? l.update.left : l.more.left), kRail};
    return l;
}

LRESULT titleBarHitTest(const TitleBarLayout& l, float clientHeight, float x, float y, float topResize) {
    if (x < 0.f || y < 0.f || x >= l.rail.right || y >= clientHeight) return HTNOWHERE;
    if (y < topResize) {
        if (x < topResize) return HTTOPLEFT;
        if (x >= l.rail.right - topResize) return HTTOPRIGHT;
        return HTTOP;
    }
    if (!l.rail.contains(x, y)) return HTCLIENT;
    if (l.close.contains(x, y)) return HTCLOSE;
    if (l.maximize.contains(x, y)) return HTMAXBUTTON;
    if (l.minimize.contains(x, y)) return HTMINBUTTON;
    if (l.more.contains(x, y) || l.update.contains(x, y)) return HTCLIENT;
    return HTCAPTION;
}

RECT leaveAutoHideGap(RECT client, unsigned edges) {
    if (edges & AutoHide::Left) client.left += 1;
    if (edges & AutoHide::Top) client.top += 1;
    if (edges & AutoHide::Right) client.right -= 1;
    if (edges & AutoHide::Bottom) client.bottom -= 1;
    return client;
}

Cap capFromHit(LRESULT hit) {
    switch (hit) {
        case HTMINBUTTON: return Cap::Minimize;
        case HTMAXBUTTON: return Cap::Maximize;
        case HTCLOSE: return Cap::Close;
        default: return Cap::None;
    }
}

void TitleBar::prepareWindow(HWND hwnd) {
    // Both attributes are cosmetic and unsupported before Windows 11 (corners) or 10 20H1 (dark
    // frame); a failure leaves the square, light system frame and nothing else changes.
    const DWM_WINDOW_CORNER_PREFERENCE corners = DWMWCP_ROUND;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof corners);
    const BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof dark);
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

LRESULT TitleBar::hitTest(HWND hwnd, LPARAM screenPoint) const {
    POINT p{GET_X_LPARAM(screenPoint), GET_Y_LPARAM(screenPoint)};
    ScreenToClient(hwnd, &p);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const float s = dipScale(hwnd);
    const float band = IsZoomed(hwnd) ? 0.f : resizeBandPx(hwnd) / s;
    return titleBarHitTest(titleBarLayout(rc.right / s, update_), rc.bottom / s, p.x / s, p.y / s, band);
}

void TitleBar::setHover(HWND hwnd, Cap cap) {
    if (cap != Cap::None && !tracking_) {
        // WM_NCMOUSELEAVE is how a hover over the caps ends when the pointer leaves the window.
        TRACKMOUSEEVENT t{sizeof t, TME_LEAVE | TME_NONCLIENT, hwnd, 0};
        tracking_ = TrackMouseEvent(&t) != FALSE;
    }
    if (cap == hovered_) return;
    hovered_ = cap;
    invalidateRail(hwnd);
}

bool TitleBar::handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result) {
    switch (msg) {
        case WM_NCCALCSIZE: {
            if (!wParam) return false;
            // Let Windows size the left, right and bottom frame (its invisible resize borders),
            // then give the caption's height back to the client area.
            auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam);
            const LONG top = params->rgrc[0].top;
            *result = DefWindowProcW(hwnd, msg, wParam, lParam);
            params->rgrc[0].top = top;
            if (IsZoomed(hwnd)) {
                // A maximised window hangs its frame off the monitor edge; keep the rail on screen.
                params->rgrc[0].top += resizeBandPx(hwnd);
                // A window covering the whole monitor hides an auto-hide taskbar for good; one
                // uncovered pixel on its edge lets the pointer still reveal it.
                params->rgrc[0] = leaveAutoHideGap(params->rgrc[0], autoHideEdges(hwnd));
            }
            return true;
        }
        case WM_NCHITTEST: {
            // DefWindowProc still owns the side and bottom frame; only its "client" answers are refined.
            const LRESULT native = DefWindowProcW(hwnd, msg, wParam, lParam);
            *result = native == HTCLIENT ? hitTest(hwnd, lParam) : native;
            return true;
        }
        case WM_NCMOUSEMOVE:
            setHover(hwnd, capFromHit(LRESULT(wParam)));
            return false;  // DefWindowProc runs the snap-layout hover on HTMAXBUTTON
        case WM_NCMOUSELEAVE:
            tracking_ = false;
            pressed_ = Cap::None;
            setHover(hwnd, Cap::None);
            invalidateRail(hwnd);
            return false;
        case WM_MOUSEMOVE:
            if (hovered_ != Cap::None) setHover(hwnd, Cap::None);
            return false;
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK: {
            const Cap cap = capFromHit(LRESULT(wParam));
            if (cap == Cap::None) return false;
            // Not passed on: DefWindowProc would start the classic caption-button loop and paint
            // the old buttons over ours.
            pressed_ = cap;
            invalidateRail(hwnd);
            *result = 0;
            return true;
        }
        case WM_NCLBUTTONUP: {
            const Cap cap = capFromHit(LRESULT(wParam));
            const Cap was = pressed_;
            if (was == Cap::None && cap == Cap::None) return false;
            pressed_ = Cap::None;
            invalidateRail(hwnd);
            *result = 0;
            // The system command keeps the native animations, the snap rules and WM_CLOSE handling.
            if (cap != Cap::None && cap == was) SendMessageW(hwnd, WM_SYSCOMMAND, sysCommandFor(hwnd, cap), lParam);
            return true;
        }
        case WM_LBUTTONUP:
            if (pressed_ != Cap::None) {
                pressed_ = Cap::None;
                invalidateRail(hwnd);
            }
            return false;
        case WM_NCACTIVATE:
            // Documented (learn.microsoft.com, WM_NCACTIVATE): lParam -1 makes DefWindowProc skip
            // repainting the non-client area, so no classic caption piece is drawn over the rail;
            // its return value still allows or refuses the activation change. Minimised windows
            // get the default handling, as the same page asks.
            if (IsIconic(hwnd)) return false;
            *result = DefWindowProcW(hwnd, msg, wParam, -1);
            return true;
        case WM_ACTIVATE:
            active_ = LOWORD(wParam) != WA_INACTIVE;
            invalidateRail(hwnd);
            return false;
        case WM_DPICHANGED: {
            // Per-monitor v2: take the rectangle Windows suggests for the new monitor's DPI; the
            // resulting WM_SIZE resizes the swap chain at GetDpiForWindow's new value.
            const RECT* r = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            // When the pixel size happens to stay the same no WM_SIZE follows, so the new DPI is
            // handed to the graphics here; otherwise text would keep the old monitor's scale.
            if (gfx_) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                gfx_->resize(UINT(rc.right), UINT(rc.bottom), float(LOWORD(wParam)));
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            *result = 0;
            return true;
        }
        default:
            return false;
    }
}

ID2D1PathGeometry* TitleBar::restoreBack(ID2D1Factory1* factory) const {
    if (!factory) return nullptr;
    // Factory resources outlive device loss, so the figure is built once per factory, in glyph
    // units (the 10x10 viewBox), and placed with a translation when drawn.
    if (restoreBack_ && restoreFactory_.Get() == factory) return restoreBack_.Get();
    restoreBack_.Reset();
    restoreFactory_ = factory;
    ComPtr<ID2D1PathGeometry> back;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(factory->CreatePathGeometry(&back)) || FAILED(back->Open(&sink))) return nullptr;
    sink->BeginFigure({2.5f, 2.5f}, D2D1_FIGURE_BEGIN_HOLLOW);
    const D2D1_POINT_2F pts[] = {{2.5f, .5f}, {9.5f, .5f}, {9.5f, 7.5f}, {7.5f, 7.5f}};
    sink->AddLines(pts, UINT32(std::size(pts)));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    if (FAILED(sink->Close())) return nullptr;
    restoreBack_ = back;
    return restoreBack_.Get();
}

void TitleBar::drawMore(Gfx& gfx, float clientWidth, bool hot) const {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const RectF box = titleBarLayout(clientWidth).more;
    if (box.left < kS7) return;  // no room left of the caps
    if (hot) {
        const D2D1_RECT_F r{box.left, box.top, box.right, box.bottom};
        dc->FillRectangle(&r, gfx.brush(kCapHover));
    }
    // Three 2.4 DIP dots, 5 DIP apart, in the caps' ink, on the caps' 10 DIP glyph line.
    ID2D1SolidColorBrush* b = gfx.brush(hot ? kPearl : active_ ? kDim : kUnlit);
    const float cx = (box.left + box.right) / 2.f, cy = kRail / 2.f;
    for (int i = -1; i <= 1; ++i) dc->FillEllipse({{cx + 5.f * float(i), cy}, 1.2f, 1.2f}, b);
}

void TitleBar::drawUpdate(Gfx& gfx, float clientWidth, float scale, bool hot) const {
    ID2D1DeviceContext* dc = gfx.dc();
    const RectF box = titleBarLayout(clientWidth, update_).update;
    if (!dc || box.right <= box.left) return;
    const D2D1_ROUNDED_RECT capsule{{box.left, box.top, box.right, box.bottom}, kUpdateH / 2.f, kUpdateH / 2.f};
    dc->FillRoundedRectangle(capsule, gfx.brush(kAccent, hot ? 0.3f : 0.16f));
    const TextRun run{TextStyle::Button, hot ? kPearl : kAccent, 1.f, kTsm};
    const LineBox b = lineBox(kTsm, scale);
    drawText(gfx, run, str::kUpdateButton, (box.left + box.right) / 2.f, box.top + (kUpdateH - b.height()) / 2.f + b.ascent,
             Align::Center);
}

void TitleBar::draw(Gfx& gfx, float clientWidth, bool maximized) const {
    ID2D1DeviceContext* dc = gfx.dc();
    if (!dc) return;
    const TitleBarLayout l = titleBarLayout(clientWidth);
    // An inactive window's rail steps down one tone, like the native caption does.
    const std::uint32_t ink = active_ ? kDim : kUnlit;

    // The rail carries only the caps: the maker's name sits by the wordmark below ("by Galactrex")
    // and the Galactrex mark only in About.
    const struct {
        Cap cap;
        RectF box;
    } caps[] = {{Cap::Minimize, l.minimize}, {Cap::Maximize, l.maximize}, {Cap::Close, l.close}};
    for (const auto& c : caps) {
        const bool hot = hovered_ == c.cap || pressed_ == c.cap;
        std::uint32_t glyph = ink;
        if (hot) {
            const D2D1_RECT_F box{c.box.left, c.box.top, c.box.right, c.box.bottom};
            if (c.cap == Cap::Close) {
                dc->FillRectangle(&box, gfx.brush(kCaptionCloseHot, pressed_ == c.cap ? kClosePressedAlpha : 1.f));
            } else {
                dc->FillRectangle(&box, gfx.brush(pressed_ == c.cap ? kCapPressed : kCapHover));
            }
            glyph = kPearl;
        }
        // .caps span { display: grid; place-items: center } puts the 10x10 SVG at (19, 12).
        const float ox = c.box.left + (kS8 - kGlyph) / 2.f;
        const float oy = c.box.top + (kRail - kGlyph) / 2.f;
        ID2D1SolidColorBrush* b = gfx.brush(glyph);
        // .caps svg { stroke-width: 1; fill: none }, SVG defaults: butt caps, miter joins.
        switch (c.cap) {
            case Cap::Minimize:  // <path d="M0 5.5h10"/>
                dc->DrawLine({ox, oy + 5.5f}, {ox + 10.f, oy + 5.5f}, b, 1.f);
                break;
            case Cap::Maximize:
                if (!maximized) {  // <rect x=".5" y=".5" width="9" height="9"/>
                    const D2D1_RECT_F r{ox + .5f, oy + .5f, ox + 9.5f, oy + 9.5f};
                    dc->DrawRectangle(&r, b, 1.f);
                } else {
                    // Restore: the same square at 7x7, with the back square's visible corner behind it.
                    const D2D1_RECT_F front{ox + .5f, oy + 2.5f, ox + 7.5f, oy + 9.5f};
                    dc->DrawRectangle(&front, b, 1.f);
                    if (ID2D1PathGeometry* back = restoreBack(gfx.d2d())) {
                        D2D1_MATRIX_3X2_F saved{};
                        dc->GetTransform(&saved);
                        dc->SetTransform(D2D1::Matrix3x2F::Translation(ox, oy) * saved);
                        dc->DrawGeometry(back, b, 1.f);
                        dc->SetTransform(&saved);
                    }
                }
                break;
            case Cap::Close:  // <path d="M0 0l10 10M10 0L0 10"/>
                dc->DrawLine({ox, oy}, {ox + 10.f, oy + 10.f}, b, 1.f);
                dc->DrawLine({ox + 10.f, oy}, {ox, oy + 10.f}, b, 1.f);
                break;
            case Cap::None:
                break;
        }
    }
}

}  // namespace om::ui
