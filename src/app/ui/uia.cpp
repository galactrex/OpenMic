#include "app/ui/uia.h"

#include <atomic>
#include <optional>

namespace om::ui {

namespace {

// Client DIPs to the screen pixels UIA works in.
UiaRect screenRect(HWND hwnd, const Rect& r) {
    const double s = double(GetDpiForWindow(hwnd)) / 96.0;
    POINT o{0, 0};
    ClientToScreen(hwnd, &o);
    return {o.x + r.x * s, o.y + r.y * s, r.w * s, r.h * s};
}

HRESULT bstrVariant(VARIANT* v, const std::wstring& s) {
    v->vt = VT_BSTR;
    v->bstrVal = SysAllocString(s.c_str());
    return v->bstrVal ? S_OK : E_OUTOFMEMORY;
}

CONTROLTYPEID controlType(AccRole r) {
    switch (r) {
    case AccRole::Button:
    case AccRole::Toggle: return UIA_ButtonControlTypeId;
    case AccRole::Range: return UIA_SliderControlTypeId;
    case AccRole::Text: return UIA_TextControlTypeId;
    case AccRole::Edit: return UIA_EditControlTypeId;
    case AccRole::MenuItem: return UIA_MenuItemControlTypeId;
    }
    return UIA_CustomControlTypeId;
}

}  // namespace

class Item;

struct Uia::Root : IRawElementProviderSimple, IRawElementProviderFragment, IRawElementProviderFragmentRoot {
    std::atomic<ULONG> refs{1};
    HWND hwnd;
    AccSource* source;

    Root(HWND h, AccSource* s) : hwnd(h), source(s) {}

    std::vector<AccItem> items() { return source ? source->accItems() : std::vector<AccItem>{}; }
    // The item with this id as it is now, and its index among the items.
    std::optional<AccItem> find(int id, int* index = nullptr) {
        const std::vector<AccItem> all = items();
        for (size_t i = 0; i < all.size(); ++i)
            if (all[i].id == id) {
                if (index) *index = int(i);
                return all[i];
            }
        return std::nullopt;
    }
    IRawElementProviderFragment* fragmentAt(int index);

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple))
            *out = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment))
            *out = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IRawElementProviderFragmentRoot))
            *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs;
        if (n == 0) delete this;
        return n;
    }

    // IRawElementProviderSimple
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* r) override {
        *r = ProviderOptions(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** r) override {
        *r = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* v) override {
        v->vt = VT_EMPTY;
        if (!source) return UIA_E_ELEMENTNOTAVAILABLE;
        if (id == UIA_NamePropertyId) return bstrVariant(v, L"OpenMic");
        return S_OK;  // the window's own provider supplies the rest
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** r) override {
        if (!source) {
            *r = nullptr;
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        return UiaHostProviderFromHwnd(hwnd, r);
    }

    // IRawElementProviderFragment
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection d, IRawElementProviderFragment** r) override {
        *r = nullptr;
        if (!source) return UIA_E_ELEMENTNOTAVAILABLE;
        const int n = int(items().size());
        if (d == NavigateDirection_FirstChild && n > 0) *r = fragmentAt(0);
        if (d == NavigateDirection_LastChild && n > 0) *r = fragmentAt(n - 1);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** r) override {
        *r = nullptr;  // the host's window supplies the root's id
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* r) override {
        *r = {};  // the host's window supplies the root's box
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** r) override {
        *r = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** r) override {
        *r = this;
        AddRef();
        return S_OK;
    }

    // IRawElementProviderFragmentRoot
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** r) override;
    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** r) override;
};

// One item of the list. It holds only its id: everything else is read from the source per call.
class Item : public IRawElementProviderSimple,
             public IRawElementProviderFragment,
             public IInvokeProvider,
             public IToggleProvider,
             public IRangeValueProvider,
             public IValueProvider {
public:
    Item(Uia::Root* root, int id) : root_(root), id_(id) { root_->AddRef(); }
    ~Item() { root_->Release(); }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (!out) return E_POINTER;
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple))
            *out = static_cast<IRawElementProviderSimple*>(this);
        else if (riid == __uuidof(IRawElementProviderFragment))
            *out = static_cast<IRawElementProviderFragment*>(this);
        else if (riid == __uuidof(IInvokeProvider))
            *out = static_cast<IInvokeProvider*>(this);
        else if (riid == __uuidof(IToggleProvider))
            *out = static_cast<IToggleProvider*>(this);
        else if (riid == __uuidof(IRangeValueProvider))
            *out = static_cast<IRangeValueProvider*>(this);
        else if (riid == __uuidof(IValueProvider))
            *out = static_cast<IValueProvider*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG n = --refs_;
        if (n == 0) delete this;
        return n;
    }

    // IRawElementProviderSimple
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* r) override {
        *r = ProviderOptions(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID p, IUnknown** r) override {
        *r = nullptr;
        const std::optional<AccItem> it = root_->find(id_);
        if (!it) return UIA_E_ELEMENTNOTAVAILABLE;
        const AccRole role = it->role;
        const bool has = (p == UIA_InvokePatternId && (role == AccRole::Button || role == AccRole::MenuItem)) ||
                         (p == UIA_TogglePatternId && role == AccRole::Toggle) ||
                         (p == UIA_RangeValuePatternId && role == AccRole::Range) ||
                         (p == UIA_ValuePatternId && role == AccRole::Edit);
        if (has) {
            *r = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* v) override {
        v->vt = VT_EMPTY;
        const std::optional<AccItem> it = root_->find(id_);
        if (!it) return UIA_E_ELEMENTNOTAVAILABLE;
        const bool interactive = it->role != AccRole::Text;
        switch (id) {
        case UIA_NamePropertyId: return bstrVariant(v, it->name);
        case UIA_ControlTypePropertyId:
            v->vt = VT_I4;
            v->lVal = controlType(it->role);
            break;
        case UIA_AutomationIdPropertyId: return bstrVariant(v, L"om." + std::to_wstring(id_));
        case UIA_IsKeyboardFocusablePropertyId:
            v->vt = VT_BOOL;
            v->boolVal = interactive ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_HasKeyboardFocusPropertyId:
            v->vt = VT_BOOL;
            v->boolVal = it->focused ? VARIANT_TRUE : VARIANT_FALSE;
            break;
        case UIA_IsEnabledPropertyId:
        case UIA_IsControlElementPropertyId:
        case UIA_IsContentElementPropertyId:
            v->vt = VT_BOOL;
            v->boolVal = VARIANT_TRUE;
            break;
        case UIA_SelectionItemIsSelectedPropertyId:
            if (it->role == AccRole::MenuItem) {
                v->vt = VT_BOOL;
                v->boolVal = it->on ? VARIANT_TRUE : VARIANT_FALSE;
            }
            break;
        default: break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** r) override {
        *r = nullptr;
        return S_OK;
    }

    // IRawElementProviderFragment
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection d, IRawElementProviderFragment** r) override {
        *r = nullptr;
        int index = -1;
        if (!root_->find(id_, &index)) return UIA_E_ELEMENTNOTAVAILABLE;
        const int n = int(root_->items().size());
        switch (d) {
        case NavigateDirection_Parent:
            *r = root_;
            root_->AddRef();
            break;
        case NavigateDirection_NextSibling:
            if (index + 1 < n) *r = root_->fragmentAt(index + 1);
            break;
        case NavigateDirection_PreviousSibling:
            if (index > 0) *r = root_->fragmentAt(index - 1);
            break;
        default: break;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** r) override {
        const int ids[] = {UiaAppendRuntimeId, id_};
        *r = SafeArrayCreateVector(VT_I4, 0, 2);
        if (!*r) return E_OUTOFMEMORY;
        for (LONG i = 0; i < 2; ++i) SafeArrayPutElement(*r, &i, const_cast<int*>(&ids[i]));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* r) override {
        const std::optional<AccItem> it = root_->find(id_);
        if (!it) return UIA_E_ELEMENTNOTAVAILABLE;
        *r = screenRect(root_->hwnd, it->rect);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** r) override {
        *r = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE SetFocus() override { return S_OK; }
    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** r) override {
        *r = root_;
        root_->AddRef();
        return S_OK;
    }

    // IInvokeProvider
    HRESULT STDMETHODCALLTYPE Invoke() override {
        if (!root_->source || !root_->find(id_)) return UIA_E_ELEMENTNOTAVAILABLE;
        root_->source->accInvoke(id_);
        return S_OK;
    }
    // IToggleProvider
    HRESULT STDMETHODCALLTYPE Toggle() override {
        if (!root_->source || !root_->find(id_)) return UIA_E_ELEMENTNOTAVAILABLE;
        root_->source->accToggle(id_);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* r) override {
        const std::optional<AccItem> it = root_->find(id_);
        if (!it) return UIA_E_ELEMENTNOTAVAILABLE;
        *r = it->on ? ToggleState_On : ToggleState_Off;
        return S_OK;
    }
    // IRangeValueProvider
    HRESULT STDMETHODCALLTYPE SetValue(double v) override {
        const std::optional<AccItem> it = root_->find(id_);
        if (!it || !root_->source) return UIA_E_ELEMENTNOTAVAILABLE;
        if (!(v >= it->min && v <= it->max)) return E_INVALIDARG;
        root_->source->accSetRange(id_, v);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Value(double* r) override { return range(r, &AccItem::value); }
    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* r) override {
        *r = FALSE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Maximum(double* r) override { return range(r, &AccItem::max); }
    HRESULT STDMETHODCALLTYPE get_Minimum(double* r) override { return range(r, &AccItem::min); }
    HRESULT STDMETHODCALLTYPE get_LargeChange(double* r) override { return range(r, &AccItem::largeStep); }
    HRESULT STDMETHODCALLTYPE get_SmallChange(double* r) override { return range(r, &AccItem::smallStep); }
    // IValueProvider
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR v) override {
        if (!v) return E_INVALIDARG;
        if (!root_->source || !root_->find(id_)) return UIA_E_ELEMENTNOTAVAILABLE;
        root_->source->accSetText(id_, v);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_Value(BSTR* r) override {
        const std::optional<AccItem> it = root_->find(id_);
        if (!it) return UIA_E_ELEMENTNOTAVAILABLE;
        *r = SysAllocString(it->text.c_str());
        return *r ? S_OK : E_OUTOFMEMORY;
    }

private:
    HRESULT range(double* r, double AccItem::* field) {
        const std::optional<AccItem> it = root_->find(id_);
        if (!it) return UIA_E_ELEMENTNOTAVAILABLE;
        *r = (*it).*field;
        return S_OK;
    }

    std::atomic<ULONG> refs_{1};
    Uia::Root* root_;
    int id_;
};

IRawElementProviderFragment* Uia::Root::fragmentAt(int index) {
    const std::vector<AccItem> all = items();
    if (index < 0 || index >= int(all.size())) return nullptr;
    return new Item(this, all[size_t(index)].id);  // the caller owns this reference
}

HRESULT Uia::Root::ElementProviderFromPoint(double x, double y, IRawElementProviderFragment** r) {
    *r = nullptr;
    if (!source) return UIA_E_ELEMENTNOTAVAILABLE;
    const std::vector<AccItem> all = items();
    // The last item drawn is on top (menus and sheets come last).
    for (int i = int(all.size()) - 1; i >= 0; --i) {
        const UiaRect b = screenRect(hwnd, all[size_t(i)].rect);
        if (x >= b.left && x < b.left + b.width && y >= b.top && y < b.top + b.height) {
            *r = new Item(this, all[size_t(i)].id);
            return S_OK;
        }
    }
    return S_OK;
}

HRESULT Uia::Root::GetFocus(IRawElementProviderFragment** r) {
    *r = nullptr;
    for (const AccItem& it : items())
        if (it.focused) *r = new Item(this, it.id);
    return S_OK;
}

Uia::Uia(HWND hwnd, AccSource& source) : root_(new Root(hwnd, &source)) {}

Uia::~Uia() {
    detach();
    root_->Release();
}

IRawElementProviderSimple* Uia::provider() const { return root_; }

void Uia::detach() {
    if (!root_->source) return;
    root_->source = nullptr;
    UiaDisconnectProvider(root_);
}

void Uia::focusChanged(int id) {
    if (!root_->source || !UiaClientsAreListening() || !root_->find(id)) return;
    Item* it = new Item(root_, id);
    UiaRaiseAutomationEvent(it, UIA_AutomationFocusChangedEventId);
    it->Release();
}

}  // namespace om::ui
