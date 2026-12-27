#pragma once
// Concept B's custom title bar: a 34 DIP rail with the Galactrex mark and name on the left and minimise, maximise
// and close caps (48 DIP wide each) drawn from the concept's SVGs. The window keeps its native
// left, right and bottom resize frame; only the caption is replaced (WM_NCCALCSIZE), and
// WM_NCHITTEST answers HTMAXBUTTON over the maximise cap so Windows 11 snap layouts appear.
#include <windows.h>
#include <d2d1_1.h>
#include <wrl/client.h>

namespace om::ui {

class Gfx;

struct RectF {
    float left = 0, top = 0, right = 0, bottom = 0;
    bool contains(float x, float y) const { return x >= left && x < right && y >= top && y < bottom; }
};

enum class Cap { None, Minimize, Maximize, Close };

// Rail geometry in DIPs for a client area clientWidth DIPs wide, from the concept's CSS:
// .titlebar { padding-left: var(--s7) } and .caps span { width: var(--s8) } at height var(--rail).
struct TitleBarLayout {
    RectF rail;
    RectF title;  // the maker's mark and name, vertically centred in the rail
    RectF more;   // the app menu's cap, left of minimise: the window's control (HTCLIENT)
    RectF update;  // the Update button, left of the app menu's cap; empty while there is none
    RectF minimize;
    RectF maximize;
    RectF close;
};
TitleBarLayout titleBarLayout(float clientWidth, bool update = false);

// Pure hit test for a client point in DIPs. topResize is the depth of the top resize band (zero
// when maximised: a maximised window has no top edge to drag). Precedence follows the native
// caption: the resize band wins over the caps, the caps over the caption, and everything below
// the rail is client.
// The app menu's cap and the Update button answer HTCLIENT, so their clicks reach the window.
// Returns HTTOPLEFT/HTTOP/HTTOPRIGHT, HTMINBUTTON, HTMAXBUTTON, HTCLOSE, HTCAPTION, HTCLIENT,
// or HTNOWHERE for points outside the client area.
LRESULT titleBarHitTest(const TitleBarLayout& layout, float clientHeight, float x, float y, float topResize);

// Monitor edges with an auto-hide taskbar, as bits.
namespace AutoHide {
inline constexpr unsigned Left = 1, Top = 2, Right = 4, Bottom = 8;
}
// A maximised client rectangle with one pixel left uncovered on each auto-hide edge.
RECT leaveAutoHideGap(RECT client, unsigned edges);

// HTMINBUTTON/HTMAXBUTTON/HTCLOSE to their cap; anything else is Cap::None.
Cap capFromHit(LRESULT hit);

class TitleBar {
public:
    // Rounded corners and a dark system frame from DWM, then a frame change so WM_NCCALCSIZE runs.
    static void prepareWindow(HWND hwnd);

    // The graphics to tell about a DPI change (WM_DPICHANGED). Optional; not owned.
    void attach(Gfx* gfx) { gfx_ = gfx; }

    // Call first from the window procedure. Returns true when the message was fully handled and
    // *result must be returned; false means pass it on (to DefWindowProc or the app).
    bool handleMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, LRESULT* result);

    // Draws the rail's text and caps (not its background: the app's gradient runs under it).
    // While maximised the maximise glyph becomes the restore glyph (two offset squares, same stroke).
    void draw(Gfx& gfx, float clientWidth, bool maximized) const;

    // Draws the app menu's cap (three dots): hot under the pointer or while its menu is open.
    void drawMore(Gfx& gfx, float clientWidth, bool hot) const;

    // The Update button is there only while a new version is ready.
    void showUpdate(bool on) { update_ = on; }
    void drawUpdate(Gfx& gfx, float clientWidth, float scale, bool hot) const;

    Cap hovered() const { return hovered_; }
    Cap pressed() const { return pressed_; }

private:
    void setHover(HWND hwnd, Cap cap);
    LRESULT hitTest(HWND hwnd, LPARAM screenPoint) const;
    ID2D1PathGeometry* restoreBack(ID2D1Factory1* factory) const;

    Cap hovered_ = Cap::None;
    Cap pressed_ = Cap::None;
    bool active_ = true;
    bool update_ = false;
    bool tracking_ = false;
    Gfx* gfx_ = nullptr;
    mutable Microsoft::WRL::ComPtr<ID2D1PathGeometry> restoreBack_;
    mutable Microsoft::WRL::ComPtr<ID2D1Factory1> restoreFactory_;
};

}  // namespace om::ui
