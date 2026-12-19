#pragma once
// UI Automation for the custom-drawn OpenMic window (D4: Narrator in v1). Nothing in the window is
// a native control, so the window describes what it shows as a flat list of items (AccSource),
// and this provider turns that list into a UIA tree: one root for the window, one child per item.
// Buttons and menu rows invoke, A/B and power toggle, bands and stages are range values, the name
// field takes text. The list is read again on every UIA call, so it always matches the screen.
#include "app/ui/layout.h"

#include <windows.h>

// WIN32_LEAN_AND_MEAN leaves out the COM headers UIAutomation.h builds on.
#include <ole2.h>
#include <UIAutomation.h>

#include <string>
#include <vector>

namespace om::ui {

enum class AccRole { Button, Toggle, Range, Text, Edit, MenuItem };

struct AccItem {
    int id = 0;  // stable while the item is shown: UIA's runtime id
    AccRole role = AccRole::Button;
    std::wstring name;
    Rect rect;              // client DIPs
    bool on = false;        // Toggle: on; MenuItem: the selected row
    double value = 0, min = 0, max = 0, smallStep = 1, largeStep = 1;  // Range
    std::wstring text;      // Edit: its text
    bool focused = false;   // has the keyboard focus
};

class AccSource {
public:
    virtual ~AccSource() = default;
    virtual std::vector<AccItem> accItems() = 0;
    virtual void accInvoke(int id) = 0;
    virtual void accToggle(int id) = 0;
    virtual void accSetRange(int id, double value) = 0;
    virtual void accSetText(int id, const std::wstring& text) = 0;
};

// The window's root provider. The window answers WM_GETOBJECT for UiaRootObjectId with
// UiaReturnRawElementProvider(hwnd, wParam, lParam, provider()) and calls detach() before it is
// destroyed, so a client holding an element gets UIA_E_ELEMENTNOTAVAILABLE, never a dead source.
class Uia {
public:
    Uia(HWND hwnd, AccSource& source);
    ~Uia();
    Uia(const Uia&) = delete;
    Uia& operator=(const Uia&) = delete;
    IRawElementProviderSimple* provider() const;
    void detach();
    // Tells listening clients that the keyboard focus moved to the item with this id.
    void focusChanged(int id);

    struct Root;  // the COM object; public so the item objects in uia.cpp can name it

private:
    Root* root_ = nullptr;
};

}  // namespace om::ui
