#include "win32_accessibility.hpp"

#include <keel/ui/core/semantic_surface.hpp>

#include "win32_support.hpp"
#include <UIAutomation.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace keel::ui::platform::detail {

namespace {

/// The control type a role reads as. A Knob is a slider: UI Automation has no rotary control, and
/// a slider is what a screen reader already knows how to announce and step.
[[nodiscard]] long controlTypeOf(SemanticRole role) noexcept {
    switch (role) {
    case SemanticRole::Group:
        return UIA_GroupControlTypeId;
    case SemanticRole::Panel:
        return UIA_PaneControlTypeId;
    case SemanticRole::Label:
        return UIA_TextControlTypeId;
    case SemanticRole::Button:
        return UIA_ButtonControlTypeId;
    case SemanticRole::Toggle:
        return UIA_CheckBoxControlTypeId;
    case SemanticRole::Slider:
    case SemanticRole::Knob:
        return UIA_SliderControlTypeId;
    case SemanticRole::Meter:
        return UIA_ProgressBarControlTypeId;
    case SemanticRole::TextField:
        return UIA_EditControlTypeId;
    case SemanticRole::List:
        return UIA_ListControlTypeId;
    case SemanticRole::ListItem:
        return UIA_ListItemControlTypeId;
    case SemanticRole::Menu:
        return UIA_MenuControlTypeId;
    case SemanticRole::MenuItem:
        return UIA_MenuItemControlTypeId;
    case SemanticRole::Tab:
        return UIA_TabItemControlTypeId;
    case SemanticRole::ComboBox:
        return UIA_ComboBoxControlTypeId;
    case SemanticRole::Separator:
        return UIA_SeparatorControlTypeId;
    case SemanticRole::None:
        break;
    }
    return UIA_CustomControlTypeId;
}

[[nodiscard]] HRESULT setString(VARIANT* out, const std::string& utf8) {
    const std::wstring wide = widen(utf8);
    out->vt = VT_BSTR;
    out->bstrVal = SysAllocStringLen(wide.c_str(), static_cast<UINT>(wide.size()));
    if (out->bstrVal == nullptr) {
        VariantClear(out);
        return E_OUTOFMEMORY;
    }
    return S_OK;
}

void setBool(VARIANT* out, bool value) {
    out->vt = VT_BOOL;
    out->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
}

void setInt(VARIANT* out, long value) {
    out->vt = VT_I4;
    out->lVal = value;
}

/// Keep pattern discovery, property reads and notifications on the same advertised capabilities.
/// A ComboBox keeps its string Value pattern when its selected value becomes empty.
[[nodiscard]] bool patternWanted(PATTERNID pattern, const SemanticNode& node, const SemanticItem& item,
                                 bool isItem) noexcept {
    const SemanticActionSet& actions = isItem ? item.actions : node.actions;
    const SemanticRole role = isItem ? item.role : node.role;
    const std::string& value = isItem ? item.value : node.value;
    return (pattern == UIA_InvokePatternId && actions.has(SemanticAction::Invoke)) ||
           (pattern == UIA_TogglePatternId && actions.has(SemanticAction::Toggle)) ||
           (pattern == UIA_RangeValuePatternId && !isItem && node.hasRange &&
            actions.has(SemanticAction::SetValue)) ||
           (pattern == UIA_ValuePatternId &&
            (actions.has(SemanticAction::SetText) || !value.empty() || role == SemanticRole::ComboBox)) ||
           (pattern == UIA_SelectionItemPatternId && actions.has(SemanticAction::Select)) ||
           (pattern == UIA_ExpandCollapsePatternId && !isItem &&
            (actions.has(SemanticAction::Expand) || actions.has(SemanticAction::Collapse))) ||
           pattern == UIA_ScrollItemPatternId;
}

[[nodiscard]] ExpandCollapseState expansionOf(const SemanticNode& node) noexcept {
    return node.expanded ? ExpandCollapseState_Expanded : ExpandCollapseState_Collapsed;
}

/// A runtime id from an identity. UI Automation requires the first element to be
/// UiaAppendRuntimeId so the host window's own prefix is prepended; what follows must be unique
/// within this provider and stable for as long as the element lives, which is exactly what a slot
/// and a generation are.
[[nodiscard]] SAFEARRAY* runtimeIdOf(SemanticId id, std::uint32_t item, std::uint32_t itemEpoch) {
    const int count = item == kNoSemanticItem ? 3 : 5;
    SAFEARRAY* array = SafeArrayCreateVector(VT_I4, 0, static_cast<ULONG>(count));
    if (array == nullptr) {
        return nullptr;
    }
    const long values[5] = {UiaAppendRuntimeId, static_cast<long>(id.slot), static_cast<long>(id.generation),
                            static_cast<long>(item), static_cast<long>(itemEpoch)};
    for (long i = 0; i < count; ++i) {
        SafeArrayPutElement(array, &i, const_cast<long*>(&values[i]));
    }
    return array;
}

} // namespace

// ==================================================================================================
// The bridge: one per window, owning the surface, the window handle and the providers it hands out.
// ==================================================================================================

class NodeProvider;

/// What a provider needs in order to answer, held by shared_ptr so that a provider a screen reader
/// is still holding cannot outlive it. That is not hypothetical: a client keeps interface pointers
/// for minutes, and a plugin host destroys an editor's window whenever it likes. The window owns
/// one reference through AccessibilityBridge and every provider owns another, so the state dies
/// with the last of them and a detached provider reads a live object that simply says "gone".
struct BridgeState {
    HWND hwnd = nullptr;
    std::shared_ptr<SemanticSurface> surface;
    DWORD thread = 0;
    bool detached = false;
    float pixelScale = 0.0f; ///< the window's device pixels per scene unit; 0 until the window says

    [[nodiscard]] float pixelsPerUnit() const noexcept {
        return pixelScale > 0.0f ? pixelScale : static_cast<float>(GetDpiForWindow(hwnd)) / 96.0f;
    }

    /// UI Automation may call a provider from a thread of its own. Everything a provider reads
    /// belongs to the UI thread, so a call from anywhere else is refused rather than raced. On the
    /// single-threaded apartment a window establishes - which platform::prepareThread and the
    /// window's own OleInitialize between them arrange - COM marshals the call back here and this
    /// never fires.
    [[nodiscard]] bool onOwningThread() const noexcept { return GetCurrentThreadId() == thread; }
    [[nodiscard]] bool usable() const noexcept { return !detached && surface != nullptr && onOwningThread(); }

    /// Scene coordinates to screen pixels: the scene works in device-independent pixels, and a
    /// client wants where the thing actually is on the desk.
    [[nodiscard]] UiaRect toScreen(const Rect& scene) const noexcept {
        UiaRect out{0.0, 0.0, 0.0, 0.0};
        if (hwnd == nullptr) {
            return out;
        }
        const float scale = pixelsPerUnit();
        POINT origin{static_cast<LONG>(scene.x * scale), static_cast<LONG>(scene.y * scale)};
        ClientToScreen(hwnd, &origin);
        out.left = static_cast<double>(origin.x);
        out.top = static_cast<double>(origin.y);
        out.width = static_cast<double>(scene.width * scale);
        out.height = static_cast<double>(scene.height * scale);
        return out;
    }

    [[nodiscard]] Point fromScreen(double x, double y) const noexcept {
        if (hwnd == nullptr) {
            return {};
        }
        POINT point{static_cast<LONG>(x), static_cast<LONG>(y)};
        ScreenToClient(hwnd, &point);
        const float scale = pixelsPerUnit();
        return Point{static_cast<float>(point.x) / scale, static_cast<float>(point.y) / scale};
    }
};

using StateRef = std::shared_ptr<BridgeState>;

/// The root fragment, with a reference the caller releases. A fresh object each time on purpose:
/// UI Automation identifies a window-hosted root by the window and not by the pointer, so there is
/// nothing to cache and one fewer object whose lifetime could be got wrong.
[[nodiscard]] NodeProvider* rootProvider(const StateRef& state);
/// A provider for one identity, or null when it names nothing live. Providers are made on demand
/// and owned by whoever asked: a client holds its own reference and lets go when it is finished,
/// which is how UI Automation expects to work.
[[nodiscard]] NodeProvider* providerFor(const StateRef& state, SemanticId id, std::uint32_t item);

/// What the window owns: the state, and the subscription that turns scene changes into events.
class AccessibilityBridge final {
public:
    AccessibilityBridge(HWND hwnd, Scene& scene) : state_(std::make_shared<BridgeState>()) {
        state_->hwnd = hwnd;
        state_->surface = scene.semanticSurface();
        state_->thread = GetCurrentThreadId();
        // Events are raised from the change the surface already reports, so a knob dragged for a
        // second is one property-changed event rather than sixty.
        observer_ = state_->surface->addObserver([this] { raiseQueuedEvents(); });
    }

    ~AccessibilityBridge() { detach(); }
    AccessibilityBridge(const AccessibilityBridge&) = delete;
    AccessibilityBridge& operator=(const AccessibilityBridge&) = delete;

    /// The window has gone. The state stays alive for whatever providers a client still holds, and
    /// every one of them answers a failure from here on.
    void detach() noexcept {
        if (state_->surface != nullptr && observer_ != 0) {
            state_->surface->removeObserver(observer_);
            observer_ = 0;
        }
        state_->hwnd = nullptr;
        state_->detached = true;
    }

    [[nodiscard]] bool detached() const noexcept { return state_->detached; }
    [[nodiscard]] HWND hwnd() const noexcept { return state_->hwnd; }
    [[nodiscard]] const StateRef& state() const noexcept { return state_; }

    void raiseQueuedEvents();

private:
    StateRef state_;
    SemanticSurface::Observer observer_ = 0;
};

// ==================================================================================================
// One provider per node, and per item of a node that owns items.
// ==================================================================================================

class NodeProvider final : public IRawElementProviderSimple,
                           public IRawElementProviderFragment,
                           public IRawElementProviderFragmentRoot,
                           public IInvokeProvider,
                           public IToggleProvider,
                           public IRangeValueProvider,
                           public IValueProvider,
                           public ISelectionItemProvider,
                           public IExpandCollapseProvider,
                           public IScrollItemProvider {
public:
    NodeProvider(StateRef state, SemanticId id, std::uint32_t item, std::uint32_t itemEpoch, bool isRoot)
        : state_(std::move(state)), id_(id), item_(item), itemEpoch_(itemEpoch), isRoot_(isRoot) {}

    // ---- IUnknown ------------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        // __uuidof rather than the IID_ constants, which would need uuid.lib linked; the same
        // hand-rolled shape the drop target uses.
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IRawElementProviderSimple))) {
            *out = static_cast<IRawElementProviderSimple*>(this);
        } else if (IsEqualIID(riid, __uuidof(IRawElementProviderFragment))) {
            *out = static_cast<IRawElementProviderFragment*>(this);
        } else if (isRoot_ && IsEqualIID(riid, __uuidof(IRawElementProviderFragmentRoot))) {
            *out = static_cast<IRawElementProviderFragmentRoot*>(this);
        } else if (IsEqualIID(riid, __uuidof(IInvokeProvider)) && wants(UIA_InvokePatternId)) {
            *out = static_cast<IInvokeProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(IToggleProvider)) && wants(UIA_TogglePatternId)) {
            *out = static_cast<IToggleProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(IRangeValueProvider)) && wants(UIA_RangeValuePatternId)) {
            *out = static_cast<IRangeValueProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(IValueProvider)) && wants(UIA_ValuePatternId)) {
            // Offered whenever there is a value to read, not only when it can be written: this is
            // what makes a reader say "3000 Hz" for a knob instead of announcing a bare number, and
            // get_IsReadOnly tells it which it has.
            *out = static_cast<IValueProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(ISelectionItemProvider)) && wants(UIA_SelectionItemPatternId)) {
            *out = static_cast<ISelectionItemProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(IExpandCollapseProvider)) &&
                   wants(UIA_ExpandCollapsePatternId)) {
            *out = static_cast<IExpandCollapseProvider*>(this);
        } else if (IsEqualIID(riid, __uuidof(IScrollItemProvider))) {
            *out = static_cast<IScrollItemProvider*>(this);
        } else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = refs_.fetch_sub(1) - 1;
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    // ---- IRawElementProviderSimple -------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider |
                                            ProviderOptions_UseComThreading);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID pattern, IUnknown** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        SemanticNode node;
        SemanticItem item;
        if (!read(node, item)) {
            return S_OK;
        }
        if (patternWanted(pattern, node, item, item_ != kNoSemanticItem)) {
            *out = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID property, VARIANT* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        // VT_EMPTY means "ask the default provider", which is what a provider must return for a
        // property it does not answer rather than an error.
        VariantInit(out);
        SemanticNode node;
        SemanticItem item;
        if (!read(node, item)) {
            return S_OK;
        }
        const bool isItem = item_ != kNoSemanticItem;
        switch (property) {
        case UIA_NamePropertyId:
            return setString(out, isItem ? item.name : node.name);
        case UIA_ValueValuePropertyId:
            if (patternWanted(UIA_ValuePatternId, node, item, isItem)) {
                return setString(out, isItem ? item.value : node.value);
            }
            break;
        case UIA_RangeValueValuePropertyId:
            if (patternWanted(UIA_RangeValuePatternId, node, item, isItem)) {
                out->vt = VT_R8;
                out->dblVal = static_cast<double>(node.current);
            }
            break;
        case UIA_ToggleToggleStatePropertyId:
            if (patternWanted(UIA_TogglePatternId, node, item, isItem)) {
                setInt(out, (isItem ? item.checked : node.checked) ? ToggleState_On : ToggleState_Off);
            }
            break;
        case UIA_ExpandCollapseExpandCollapseStatePropertyId:
            if (patternWanted(UIA_ExpandCollapsePatternId, node, item, isItem)) {
                setInt(out, expansionOf(node));
            }
            break;
        case UIA_ControlTypePropertyId:
            setInt(out, controlTypeOf(isItem ? item.role : node.role));
            break;
        case UIA_IsEnabledPropertyId:
            setBool(out, isItem ? item.enabled : node.enabled);
            break;
        case UIA_IsKeyboardFocusablePropertyId:
            setBool(out, !isItem && node.focusable);
            break;
        case UIA_HasKeyboardFocusPropertyId:
            setBool(out, isItem ? item.focused : node.focused);
            break;
        case UIA_IsOffscreenPropertyId:
            setBool(out, !isItem && node.offscreen);
            break;
        case UIA_IsControlElementPropertyId:
            // A control's own label is described but is not a stop: a reader that announced it
            // would read the same word twice.
            setBool(out, isItem || !node.presentational);
            break;
        case UIA_IsContentElementPropertyId:
            setBool(out, isItem || !node.presentational);
            break;
        case UIA_AutomationIdPropertyId: {
            std::string automation =
                "keel." + std::to_string(id_.slot) + "." + std::to_string(id_.generation);
            if (isItem) {
                automation += "." + std::to_string(item_);
            }
            return setString(out, automation);
        }
        case UIA_IsDialogPropertyId:
            setBool(out, !isItem && node.modal);
            break;
        default:
            break;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        // Only the fragment root is hosted in a window; every other fragment answers null, which is
        // what tells UI Automation to take its window properties from the root.
        if (!isRoot_ || state_->detached) {
            return S_OK;
        }
        return UiaHostProviderFromHwnd(state_->hwnd, out);
    }

    // ---- IRawElementProviderFragment -----------------------------------------------------------
    HRESULT STDMETHODCALLTYPE Navigate(NavigateDirection direction,
                                       IRawElementProviderFragment** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        if (!usable()) {
            return S_OK;
        }
        SemanticSurface& surface = *state_->surface.get();
        NodeProvider* found = nullptr;
        if (item_ != kNoSemanticItem) {
            // An item's family is its container and the items beside it.
            const std::uint32_t count = surface.itemCount(id_);
            switch (direction) {
            case NavigateDirection_Parent:
                found = providerFor(state_, id_, kNoSemanticItem);
                break;
            case NavigateDirection_NextSibling:
                found = item_ + 1 < count ? providerFor(state_, id_, item_ + 1) : nullptr;
                break;
            case NavigateDirection_PreviousSibling:
                found = item_ > 0 ? providerFor(state_, id_, item_ - 1) : nullptr;
                break;
            default:
                break; // an item has no children of its own
            }
        } else {
            switch (direction) {
            case NavigateDirection_Parent:
                found = isRoot_ ? nullptr : providerFor(state_, surface.parent(id_), kNoSemanticItem);
                break;
            case NavigateDirection_FirstChild:
            case NavigateDirection_LastChild: {
                // Items come first and children after, so a list's rows are where a reader looks
                // for them and a container that has both still reads in a sensible order.
                const std::uint32_t items = surface.itemCount(id_);
                std::vector<SemanticId> kids;
                surface.children(id_, kids);
                if (direction == NavigateDirection_FirstChild) {
                    found = items > 0 ? providerFor(state_, id_, 0)
                                      : (kids.empty() ? nullptr
                                                      : providerFor(state_, kids.front(), kNoSemanticItem));
                } else {
                    found = !kids.empty() ? providerFor(state_, kids.back(), kNoSemanticItem)
                                          : (items > 0 ? providerFor(state_, id_, items - 1) : nullptr);
                }
                break;
            }
            case NavigateDirection_NextSibling:
            case NavigateDirection_PreviousSibling: {
                if (isRoot_) {
                    break;
                }
                std::vector<SemanticId> siblings;
                surface.children(surface.parent(id_), siblings);
                for (std::size_t i = 0; i < siblings.size(); ++i) {
                    if (!(siblings[i] == id_)) {
                        continue;
                    }
                    if (direction == NavigateDirection_NextSibling) {
                        found = i + 1 < siblings.size()
                                    ? providerFor(state_, siblings[i + 1], kNoSemanticItem)
                                    : nullptr;
                    } else {
                        found = i > 0 ? providerFor(state_, siblings[i - 1], kNoSemanticItem) : nullptr;
                    }
                    break;
                }
                break;
            }
            default:
                break;
            }
        }
        if (found != nullptr) {
            *out = static_cast<IRawElementProviderFragment*>(found);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetRuntimeId(SAFEARRAY** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        // The root is hosted in a window, and a hosted top-level element returns null so that the
        // window's own runtime id is used.
        *out = isRoot_ ? nullptr : runtimeIdOf(id_, item_, itemEpoch_);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE get_BoundingRectangle(UiaRect* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = UiaRect{0.0, 0.0, 0.0, 0.0};
        SemanticNode node;
        SemanticItem item;
        if (!read(node, item)) {
            return S_OK;
        }
        *out = state_->toScreen(item_ == kNoSemanticItem ? node.sceneBounds : item.bounds);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetEmbeddedFragmentRoots(SAFEARRAY** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr; // one window, one fragment root: nothing is embedded inside this tree
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetFocus() override { return act(SemanticAction::Focus); }

    HRESULT STDMETHODCALLTYPE get_FragmentRoot(IRawElementProviderFragmentRoot** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        if (!usable()) {
            return S_OK;
        }
        NodeProvider* root = rootProvider(state_);
        if (root != nullptr) {
            *out = static_cast<IRawElementProviderFragmentRoot*>(root);
        }
        return S_OK;
    }

    // ---- IRawElementProviderFragmentRoot (the root alone) --------------------------------------
    HRESULT STDMETHODCALLTYPE ElementProviderFromPoint(double x, double y,
                                                       IRawElementProviderFragment** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        if (!usable()) {
            return S_OK;
        }
        const SemanticSurface::Hit hit = state_->surface->hitTest(state_->fromScreen(x, y));
        if (!hit.id.valid()) {
            return S_OK;
        }
        if (NodeProvider* found = providerFor(state_, hit.id, hit.item); found != nullptr) {
            *out = static_cast<IRawElementProviderFragment*>(found);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetFocus(IRawElementProviderFragment** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        if (!usable()) {
            return S_OK;
        }
        const SemanticId focused = state_->surface->focus();
        if (!focused.valid()) {
            return S_OK;
        }
        // The focus can rest on an ITEM of the focused element - a menu's highlighted row, a rack
        // module's jack, a keyboard's key - and the element says which in focusedItem. Answering with
        // the element alone made a reader announce the menu and never the row, whatever the focus
        // event had said a moment before (High Wired Nerves, 2026-09-23: their workaround put the row's
        // name in the element's value, which reads as a value change, not a focus move).
        std::uint32_t item = kNoSemanticItem;
        if (SemanticNode node;
            state_->surface->describe(focused, node) && node.focusedItem < node.itemCount) {
            item = node.focusedItem;
        }
        if (NodeProvider* found = providerFor(state_, focused, item); found != nullptr) {
            *out = static_cast<IRawElementProviderFragment*>(found);
        }
        return S_OK;
    }

    // ---- the patterns --------------------------------------------------------------------------
    HRESULT STDMETHODCALLTYPE Invoke() override { return act(SemanticAction::Invoke); }

    HRESULT STDMETHODCALLTYPE Toggle() override { return act(SemanticAction::Toggle); }
    HRESULT STDMETHODCALLTYPE get_ToggleState(ToggleState* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = ToggleState_Off;
        SemanticNode node;
        SemanticItem item;
        if (read(node, item) && patternWanted(UIA_TogglePatternId, node, item, item_ != kNoSemanticItem)) {
            *out =
                (item_ == kNoSemanticItem ? node.checked : item.checked) ? ToggleState_On : ToggleState_Off;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE SetValue(double value) override {
        SemanticRequest request;
        request.action = SemanticAction::SetValue;
        request.value = static_cast<float>(value);
        request.item = item_;
        return dispatch(request);
    }
    HRESULT STDMETHODCALLTYPE get_Value(double* out) override { return range(out, &SemanticNode::current); }
    HRESULT STDMETHODCALLTYPE get_Minimum(double* out) override { return range(out, &SemanticNode::minimum); }
    HRESULT STDMETHODCALLTYPE get_Maximum(double* out) override { return range(out, &SemanticNode::maximum); }
    HRESULT STDMETHODCALLTYPE get_SmallChange(double* out) override {
        return range(out, &SemanticNode::step);
    }
    HRESULT STDMETHODCALLTYPE get_LargeChange(double* out) override {
        // What the element's page key moves, when it says. Otherwise ten small steps, which is what
        // a page key does everywhere else on the platform - but not on a stepped control, where ten
        // steps can be the whole range while the key moves one position.
        HRESULT hr = range(out, &SemanticNode::largeStep);
        if (SUCCEEDED(hr) && out != nullptr && *out <= 0.0) {
            hr = range(out, &SemanticNode::step);
            if (SUCCEEDED(hr)) {
                *out *= 10.0;
            }
        }
        return hr;
    }
    HRESULT STDMETHODCALLTYPE get_IsReadOnly(BOOL* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        SemanticNode node;
        SemanticItem item;
        *out = TRUE;
        if (read(node, item)) {
            const SemanticActionSet& actions = item_ == kNoSemanticItem ? node.actions : item.actions;
            *out = (actions.has(SemanticAction::SetValue) || actions.has(SemanticAction::SetText)) ? FALSE
                                                                                                   : TRUE;
        }
        return S_OK;
    }

    // IValueProvider shares get_IsReadOnly with IRangeValueProvider, which is why both are on the
    // one object; the text edition of the value is the formatted string the node already carries.
    HRESULT STDMETHODCALLTYPE SetValue(LPCWSTR value) override {
        const std::string utf8 = narrow(value);
        SemanticRequest request;
        request.action = SemanticAction::SetText;
        request.text = utf8;
        request.item = item_;
        return dispatch(request);
    }
    HRESULT STDMETHODCALLTYPE get_Value(BSTR* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        SemanticNode node;
        SemanticItem item;
        if (read(node, item)) {
            const std::wstring wide = widen(item_ == kNoSemanticItem ? node.value : item.value);
            *out = SysAllocStringLen(wide.c_str(), static_cast<UINT>(wide.size()));
            if (*out == nullptr) {
                return E_OUTOFMEMORY;
            }
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Select() override { return act(SemanticAction::Select); }
    HRESULT STDMETHODCALLTYPE AddToSelection() override { return act(SemanticAction::Select); }
    HRESULT STDMETHODCALLTYPE RemoveFromSelection() override {
        return UIA_E_INVALIDOPERATION; // nothing in Keel selects more than one thing at a time
    }
    HRESULT STDMETHODCALLTYPE get_IsSelected(BOOL* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        SemanticNode node;
        SemanticItem item;
        *out = FALSE;
        if (read(node, item)) {
            *out = (item_ == kNoSemanticItem ? node.selected : item.selected) ? TRUE : FALSE;
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_SelectionContainer(IRawElementProviderSimple** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        if (!usable()) {
            return S_OK;
        }
        // An item's container is the element that paints it; an element's is its semantic parent.
        const SemanticId container = item_ != kNoSemanticItem ? id_ : state_->surface->parent(id_);
        if (NodeProvider* found = providerFor(state_, container, kNoSemanticItem); found != nullptr) {
            *out = static_cast<IRawElementProviderSimple*>(found);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Expand() override { return act(SemanticAction::Expand); }
    HRESULT STDMETHODCALLTYPE Collapse() override { return act(SemanticAction::Collapse); }
    HRESULT STDMETHODCALLTYPE get_ExpandCollapseState(ExpandCollapseState* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = ExpandCollapseState_LeafNode;
        SemanticNode node;
        SemanticItem item;
        if (read(node, item) &&
            patternWanted(UIA_ExpandCollapsePatternId, node, item, item_ != kNoSemanticItem)) {
            *out = expansionOf(node);
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE ScrollIntoView() override { return act(SemanticAction::Reveal); }

    [[nodiscard]] SemanticId identity() const noexcept { return id_; }
    [[nodiscard]] std::uint32_t itemIndex() const noexcept { return item_; }

private:
    [[nodiscard]] bool matchesItem(const SemanticNode& node) const noexcept {
        return node.itemEpoch == itemEpoch_ && item_ < node.itemCount;
    }

    // An item index is a position in one version of the collection, not a persistent row ID.
    // Called only after checking the bridge is attached and we're on its owning thread.
    [[nodiscard]] bool itemIsCurrent() const {
        if (item_ == kNoSemanticItem) {
            return true;
        }
        SemanticNode node;
        return state_->surface->describe(id_, node) && matchesItem(node);
    }

    [[nodiscard]] bool usable() const { return state_->usable() && itemIsCurrent(); }

    /// Reads the node, and the item when this provider is one. False when the identity names
    /// nothing live, which is what every method answers with an empty result rather than an error:
    /// a client that outlived the element is not doing anything wrong.
    [[nodiscard]] bool read(SemanticNode& node, SemanticItem& item) const {
        if (!state_->usable()) {
            return false;
        }
        if (!state_->surface->describe(id_, node)) {
            return false;
        }
        if (item_ != kNoSemanticItem) {
            return matchesItem(node) && state_->surface->item(id_, item_, item);
        }
        return true;
    }

    [[nodiscard]] bool wants(PATTERNID pattern) const {
        SemanticNode node;
        SemanticItem item;
        if (!read(node, item)) {
            return false;
        }
        return patternWanted(pattern, node, item, item_ != kNoSemanticItem);
    }

    HRESULT range(double* out, float SemanticNode::* member) const {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = 0.0;
        SemanticNode node;
        SemanticItem item;
        if (read(node, item) &&
            patternWanted(UIA_RangeValuePatternId, node, item, item_ != kNoSemanticItem)) {
            *out = static_cast<double>(node.*member);
        }
        return S_OK;
    }

    HRESULT act(SemanticAction action) {
        SemanticRequest request;
        request.action = action;
        request.item = item_;
        return dispatch(request);
    }

    HRESULT dispatch(const SemanticRequest& request) {
        if (state_->detached || state_->surface.get() == nullptr) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        if (!state_->onOwningThread()) {
            return RPC_E_WRONG_THREAD;
        }
        // A client can retain a pattern interface across ItemsChanged, bypassing pattern discovery.
        if (!itemIsCurrent()) {
            return UIA_E_ELEMENTNOTAVAILABLE;
        }
        const base::Status status = state_->surface->perform(id_, request);
        if (status.ok()) {
            return S_OK;
        }
        // The distinction matters to a screen reader: a control that has gone is not the same as
        // one that will not do this, and neither is one that will not do it just now.
        switch (static_cast<SemanticError>(status.error().code)) {
        case SemanticError::NotFound:
        case SemanticError::Closed:
            return UIA_E_ELEMENTNOTAVAILABLE;
        case SemanticError::Unsupported:
            return UIA_E_INVALIDOPERATION;
        case SemanticError::Refused:
            break;
        }
        return UIA_E_INVALIDOPERATION;
    }

    StateRef state_;
    SemanticId id_;
    std::uint32_t item_;
    std::uint32_t itemEpoch_;
    bool isRoot_;
    std::atomic<long> refs_{1};
};

// ==================================================================================================

NodeProvider* rootProvider(const StateRef& state) {
    if (state == nullptr || state->detached || state->surface == nullptr) {
        return nullptr;
    }
    return new NodeProvider(state, state->surface->root(), kNoSemanticItem, 0, true);
}

NodeProvider* providerFor(const StateRef& state, SemanticId id, std::uint32_t item) {
    if (state == nullptr || state->detached || state->surface == nullptr || !id.valid() ||
        !state->surface->alive(id)) {
        return nullptr;
    }
    if (id == state->surface->root() && item == kNoSemanticItem) {
        return rootProvider(state);
    }
    std::uint32_t itemEpoch = 0;
    if (item != kNoSemanticItem) {
        SemanticNode node;
        if (!state->surface->describe(id, node) || item >= node.itemCount) {
            return nullptr;
        }
        itemEpoch = node.itemEpoch;
    }
    return new NodeProvider(state, id, item, itemEpoch, false);
}

void AccessibilityBridge::raiseQueuedEvents() {
    // Raising a native event can reenter UI code and destroy the window and this bridge. Retain
    // only the shared state and a private batch across those calls; never access this again.
    const StateRef state = state_;
    const std::shared_ptr<SemanticSurface> surface = state->surface;
    if (!state->usable() || surface->closed()) {
        return;
    }
    std::vector<SemanticEvent> events;
    surface->drain(events);
    // With no assistive technology listening, every event below would be described, converted and
    // raised to nobody: a provider per event, a describe per event, a string for every value with text.
    // The queue is drained all the same, so nothing piles up for a client that arrives later; it reads
    // the tree from the root when it connects. (The first review's deferred fix, which waited for Codex's
    // notification offer to land: docs/reviews/2026-11-11-framework-review.md, 3.4.)
    if (!UiaClientsAreListening()) {
        return;
    }
    const auto current = [&](const SemanticEvent& event) {
        if (!state->usable() || state->surface != surface || surface->closed() ||
            !surface->itemCurrent(event)) {
            return false;
        }
        // Removed deliberately names a retired node. Invalid tree/focus identities request a root
        // refresh after queue overflow or focus clearing; other notifications need their live node.
        return event.change == SemanticChange::Removed ||
               ((event.change == SemanticChange::TreeChanged || event.change == SemanticChange::FocusMoved) &&
                !event.id.valid()) ||
               surface->alive(event.id);
    };
    for (const SemanticEvent& event : events) {
        if (!current(event)) {
            continue;
        }
        // A provider is made only to name the thing the event is about, and released straight
        // after: UI Automation copies what it needs out of it.
        NodeProvider* provider =
            event.change == SemanticChange::Removed ? nullptr : providerFor(state, event.id, event.item);
        if (provider == nullptr) {
            // Something left, or the whole tree changed: the structure event names the root, and a
            // client re-reads from there.
            if (NodeProvider* root = rootProvider(state); root != nullptr) {
                if (current(event)) {
                    static_cast<void>(
                        UiaRaiseStructureChangedEvent(static_cast<IRawElementProviderSimple*>(root),
                                                      StructureChangeType_ChildrenInvalidated, nullptr, 0));
                }
                root->Release();
            }
            continue;
        }
        auto* simple = static_cast<IRawElementProviderSimple*>(provider);
        const auto raiseProperty = [&](PROPERTYID property, const VARIANT& after) {
            if (current(event)) {
                // The surface does not retain old property values. VT_EMPTY deliberately means
                // unknown, rather than inventing an old value from the current one.
                VARIANT before;
                VariantInit(&before);
                static_cast<void>(UiaRaiseAutomationPropertyChangedEvent(simple, property, before, after));
            }
        };
        // Describe once before any native callback. In particular, a node's numeric and formatted
        // string values come from the same snapshot; each separate raise still checks liveness.
        SemanticNode node;
        SemanticItem item;
        const bool isItem = event.item != kNoSemanticItem;
        const bool described =
            surface->describe(event.id, node) && (!isItem || surface->item(event.id, event.item, item));
        switch (event.change) {
        case SemanticChange::FocusMoved:
            if (current(event)) {
                static_cast<void>(UiaRaiseAutomationEvent(simple, UIA_AutomationFocusChangedEventId));
            }
            break;
        case SemanticChange::ValueChanged: {
            if (described) {
                const bool numeric = patternWanted(UIA_RangeValuePatternId, node, item, isItem);
                const bool text = patternWanted(UIA_ValuePatternId, node, item, isItem);
                VARIANT number;
                VARIANT string;
                VariantInit(&number);
                VariantInit(&string);
                number.vt = VT_R8;
                number.dblVal = static_cast<double>(node.current);
                const HRESULT stringResult =
                    text ? setString(&string, isItem ? item.value : node.value) : S_FALSE;
                if (numeric) {
                    raiseProperty(UIA_RangeValueValuePropertyId, number);
                }
                if (text && SUCCEEDED(stringResult)) {
                    raiseProperty(UIA_ValueValuePropertyId, string);
                }
                VariantClear(&string);
            }
            break;
        }
        case SemanticChange::NameChanged: {
            if (described) {
                VARIANT after;
                VariantInit(&after);
                if (SUCCEEDED(setString(&after, isItem ? item.name : node.name))) {
                    raiseProperty(UIA_NamePropertyId, after);
                }
                VariantClear(&after);
            }
            break;
        }
        case SemanticChange::StateChanged: {
            if (described) {
                VARIANT after;
                VariantInit(&after);
                if (patternWanted(UIA_TogglePatternId, node, item, isItem)) {
                    setInt(&after, (isItem ? item.checked : node.checked) ? ToggleState_On : ToggleState_Off);
                    raiseProperty(UIA_ToggleToggleStatePropertyId, after);
                }
                if (patternWanted(UIA_ExpandCollapsePatternId, node, item, isItem)) {
                    setInt(&after, expansionOf(node));
                    raiseProperty(UIA_ExpandCollapseExpandCollapseStatePropertyId, after);
                }
            }
            break;
        }
        case SemanticChange::SelectionChanged:
            if (current(event)) {
                static_cast<void>(UiaRaiseAutomationEvent(simple, UIA_SelectionItem_ElementSelectedEventId));
            }
            break;
        case SemanticChange::ItemsChanged:
        case SemanticChange::TreeChanged:
            if (current(event)) {
                static_cast<void>(UiaRaiseStructureChangedEvent(
                    simple, StructureChangeType_ChildrenInvalidated, nullptr, 0));
            }
            break;
        case SemanticChange::BoundsChanged:
        case SemanticChange::Removed:
            break;
        }
        provider->Release();
    }
}

// ==================================================================================================
// The module's entry points.
// ==================================================================================================

AccessibilityBridge* createAccessibility(HWND hwnd, Scene& scene) {
    if (hwnd == nullptr) {
        return nullptr;
    }
    return new AccessibilityBridge(hwnd, scene);
}

bool accessibilityGetObject(AccessibilityBridge* bridge, WPARAM wParam, LPARAM lParam, LRESULT& result) {
    // UI Automation asks with UiaRootObjectId. OBJID_CLIENT is the older Microsoft Active
    // Accessibility request, which this bridge does not answer: a half-answered IAccessible is
    // worse for a screen reader than none, because it stops the client falling back to UIA.
    if (bridge == nullptr || bridge->detached() || static_cast<long>(lParam) != UiaRootObjectId) {
        return false;
    }
    NodeProvider* root = rootProvider(bridge->state());
    if (root == nullptr) {
        return false;
    }
    result = UiaReturnRawElementProvider(bridge->hwnd(), wParam, lParam,
                                         static_cast<IRawElementProviderSimple*>(root));
    root->Release();
    return true;
}

void setAccessibilityScale(AccessibilityBridge* bridge, float scale) noexcept {
    if (bridge != nullptr) {
        bridge->state()->pixelScale = scale;
    }
}

void destroyAccessibility(AccessibilityBridge* bridge) {
    if (bridge == nullptr) {
        return;
    }
    const HWND hwnd = bridge->hwnd();
    // UI Automation caches a window's provider tree, and a client that asks again after the window
    // has gone is served that cache: without this it walks a dead tree and reads empty names. So the
    // tree is disconnected while it is still whole, before the bridge detaches.
    //
    // UiaDisconnectProvider is documented to fail with RPC_E_CANTCALLOUT_ININPUTSYNCCALL while a
    // message sent from another thread is being handled, and teardown runs from WM_DESTROY. That
    // restriction is about cross-thread sends, which InSendMessage reports; a window destroyed from
    // its own thread is not one, and the fallback covers the case where it is.
    if (NodeProvider* root = rootProvider(bridge->state()); root != nullptr) {
        if (InSendMessage() == FALSE) {
            static_cast<void>(UiaDisconnectProvider(static_cast<IRawElementProviderSimple*>(root)));
        }
        root->Release();
    }
    bridge->detach();
    // And the window is told it no longer has a provider at all, which is what a later
    // WM_GETOBJECT on a reused handle needs to be true.
    if (hwnd != nullptr) {
        static_cast<void>(UiaReturnRawElementProvider(hwnd, 0, 0, nullptr));
    }
    delete bridge;
}

bool accessibilityAvailable(HWND hwnd) noexcept {
    return hwnd != nullptr && UiaHasServerSideProvider(hwnd) != FALSE;
}

IUnknown* accessibilityRoot(AccessibilityBridge* bridge) {
    if (bridge == nullptr) {
        return nullptr;
    }
    NodeProvider* root = rootProvider(bridge->state());
    return root != nullptr ? static_cast<IUnknown*>(static_cast<IRawElementProviderSimple*>(root)) : nullptr;
}

} // namespace keel::ui::platform::detail
