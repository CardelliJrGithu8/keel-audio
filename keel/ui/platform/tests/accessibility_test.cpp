// The Windows accessibility bridge (docs/adr/0023-accessibility-model.md): a UI Automation
// provider over the scene's semantic surface. The window is real but hidden and WM_GETOBJECT is
// sent directly, so these tests need no screen reader and touch no desktop: they ask the provider
// the questions a client asks and check the answers, which is the same shape as the M38 drop-target
// tests driving IDropTarget with a data object of their own.

#include <keel/base/thread.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/core/semantic_surface.hpp>
#include <keel/ui/platform/window.hpp>
#include <keel/ui/widgets/controls.hpp>
#include <keel/ui/widgets/dropdown.hpp>
#include <keel/ui/widgets/list_view.hpp>

#include "windows/win32_accessibility.hpp"

#include <atomic>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <utility>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include <windows.h>

#include <ole2.h>   // WIN32_LEAN_AND_MEAN leaves OLE out of windows.h
#include <oleacc.h> // IAccessible, which UIAutomationCore.h refers to; and ObjectFromLresult

#include <UIAutomation.h>

using namespace keel;
using namespace keel::ui;

namespace {

constexpr char kOriginalChoice[] = "Original stage choice";
constexpr char kReplacementChoice[] = "Replacement stage choice";
constexpr char kCollapseDropdown[] = "Collapse test dropdown";
constexpr char kCommittedChoice[] = "Committed choice";

void populateChoices(ListView& list, const char* choice) {
    list.setRows({{"Anchor choice", {}, false}, {choice, {}, false}});
    list.setSelected(0);
}

// The bridge is built over the semantic model, not over particular widgets - keel/ui/platform does
// not depend on keel/ui/widgets and the layering check enforces it, which is exactly why the verb
// lives on Element. These stand-ins are therefore not a convenience: they are the contract.

/// A button: a name and one thing it does.
class TestButton final : public Element {
public:
    explicit TestButton(std::string name) : name_(std::move(name)) {}
    Size measure(const BoxConstraints& c) override { return c.constrain({80.0f, 24.0f}); }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Button;
        node.name = name_;
        node.actions.add(SemanticAction::Invoke);
    }
    base::Status perform(const SemanticRequest& request) override {
        if (request.action != SemanticAction::Invoke) {
            return Element::perform(request);
        }
        ++presses;
        return base::Status::success();
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TestButton"; }
    int presses = 0;

private:
    std::string name_;
};

/// A continuous control, which is what a knob and a slider both are to a platform.
class TestRange final : public Element {
public:
    explicit TestRange(std::string name) : name_(std::move(name)) {}
    Size measure(const BoxConstraints& c) override { return c.constrain({80.0f, 60.0f}); }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Knob;
        node.name = name_;
        node.hasRange = true;
        node.minimum = 0.0f;
        node.maximum = 1.0f;
        node.current = value;
        node.step = 0.05f;
        // The text the person is shown, which is what a reader announces: a real range control
        // always formats one, so a stand-in that does not would be testing an easier problem.
        char text[32];
        std::snprintf(text, sizeof(text), "%.0f %%", static_cast<double>(value * 100.0f));
        node.value = text;
        node.actions.add(SemanticAction::SetValue);
    }
    base::Status perform(const SemanticRequest& request) override {
        if (request.action != SemanticAction::SetValue) {
            return Element::perform(request);
        }
        value = request.value;
        return base::Status::success();
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TestRange"; }
    void notifyTestValue() { semanticChanged(SemanticChange::ValueChanged); }
    float value = 0.5f;

private:
    std::string name_;
};

/// A two-state control.
class TestToggle final : public Element {
public:
    explicit TestToggle(std::string name) : name_(std::move(name)) {}
    Size measure(const BoxConstraints& c) override { return c.constrain({80.0f, 24.0f}); }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::Toggle;
        node.name = name_;
        node.checked = checked;
        node.actions.add(SemanticAction::Toggle);
    }
    base::Status perform(const SemanticRequest& request) override {
        if (request.action != SemanticAction::Toggle) {
            return Element::perform(request);
        }
        checked = !checked;
        return base::Status::success();
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TestToggle"; }
    void notifyTestState() { semanticChanged(SemanticChange::StateChanged); }
    bool checked = false;

private:
    std::string name_;
};

/// Rows that are data rather than elements, the way a real list paints them.
class TestList final : public Element {
public:
    TestList() {
        rows = {"Init", "Pad"};
        setFocusable(true);
    }
    Size measure(const BoxConstraints& c) override { return c.constrain({120.0f, 48.0f}); }
    void describe(SemanticNode& node) const override {
        node.role = SemanticRole::List;
        node.name = "Presets";
        node.focusedItem = focusedRow; // where the keyboard focus rests inside the list, if anywhere
    }
    [[nodiscard]] std::uint32_t itemCount() const noexcept override { return static_cast<std::uint32_t>(rows.size()); }
    [[nodiscard]] bool describeItem(std::uint32_t index, SemanticItem& out) const override {
        if (index >= rows.size()) {
            return false;
        }
        out.role = SemanticRole::ListItem;
        out.name = rows[index];
        out.bounds = Rect{0.0f, static_cast<float>(index) * 24.0f, 120.0f, 24.0f};
        out.focused = index == focusedRow;
        out.actions.add(SemanticAction::Select);
        return true;
    }
    [[nodiscard]] std::string_view typeName() const noexcept override { return "TestList"; }
    std::vector<std::string> rows;
    std::uint32_t focusedRow = kNoSemanticItem;
};

/// A hidden window over a scene with one of everything the bridge has to describe.
struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;
    Scene scene;
    std::unique_ptr<platform::Window> window;
    TestRange* knob = nullptr;
    TestButton* button = nullptr;
    TestToggle* toggle = nullptr;
    TestList* list = nullptr;
    ListView* choices = nullptr;

    explicit Rig(bool withChoices = false) {
        gpu::RendererOptions ro;
        ro.backend = gpu::Backend::Software;
        auto created = gpu::Renderer::create(nrt, ro);
        if (!created.ok()) {
            return;
        }
        renderer = std::move(created.value());
        if (withChoices) {
            choices = &scene.root().emplace<ListView>();
            choices->setAccessibleName("Stage choice list");
            populateChoices(*choices, kOriginalChoice);
        } else {
            button = &scene.root().emplace<TestButton>("Run");
            toggle = &scene.root().emplace<TestToggle>("Loop");
            knob = &scene.root().emplace<TestRange>("Cutoff");
            list = &scene.root().emplace<TestList>();
        }

        platform::WindowOptions options;
        options.title = "Keel accessibility test";
        options.size = {480.0f, 320.0f};
        options.visible = false;
        auto w = platform::Window::create(nrt, options, scene, *renderer);
        if (w.ok()) {
            window = std::move(w.value());
        }
    }
    ~Rig() { platform::detail::destroyAccessibility(bridge); }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    [[nodiscard]] bool ready() const noexcept { return window != nullptr; }
    [[nodiscard]] HWND hwnd() const { return static_cast<HWND>(window->nativeHandle()); }

    /// A bridge of the test's own over the same window and scene, because the message path cannot
    /// be driven headless (see rootProvider below).
    [[nodiscard]] IUnknown* rootProvider() {
        if (bridge == nullptr) {
            bridge = platform::detail::createAccessibility(hwnd(), scene);
        }
        return platform::detail::accessibilityRoot(bridge);
    }
    platform::detail::AccessibilityBridge* bridge = nullptr;
};

struct CollapseRig {
    int changes = 0;
    Rig rig;
    Dropdown& choice;

    CollapseRig() : choice(rig.scene.root().emplace<Dropdown>(
                        std::vector<std::string>{"Uncommitted choice", kCommittedChoice}, 1)) {
        choice.setTitle(kCollapseDropdown);
        choice.setOnChange([this](std::size_t) { ++changes; });
        if (rig.ready()) {
            rig.button->setFocusable(true);
            // Opening through the provider need not focus the opener first.
            rig.scene.setFocus(rig.button);
            rig.window->renderFrame(true);
        }
    }
};

class TestValueControl final : public Element {
public:
    TestValueControl(std::string name, bool combo) : name_(std::move(name)), combo_(combo) {}
    Size measure(const BoxConstraints& c) override { return c.constrain({160.0f, 24.0f}); }
    void describe(SemanticNode& node) const override {
        node.role = combo_ ? SemanticRole::ComboBox : SemanticRole::TextField;
        node.name = name_;
        node.value = value;
        node.expanded = expanded;
        if (combo_) {
            node.actions.add(expanded ? SemanticAction::Collapse : SemanticAction::Expand);
        } else {
            node.actions.add(SemanticAction::SetText);
        }
    }
    void setTestValue(std::string text) { value = std::move(text); semanticChanged(SemanticChange::ValueChanged); }
    void setTestExpanded(bool open) { expanded = open; semanticChanged(SemanticChange::StateChanged); }
    base::Status perform(const SemanticRequest& request) override {
        if (!combo_ && request.action == SemanticAction::SetText) {
            setTestValue(std::string(request.text));
            return base::Status::success();
        }
        if (combo_ && (request.action == SemanticAction::Expand || request.action == SemanticAction::Collapse)) {
            setTestExpanded(request.action == SemanticAction::Expand);
            return base::Status::success();
        }
        return Element::perform(request);
    }
    std::string value = "initial value";
    bool expanded = false;
private:
    std::string name_;
    bool combo_;
};

struct NotificationRig {
    Rig rig{true};
    TestValueControl& field = rig.scene.root().emplace<TestValueControl>("Event text", false);
    TestValueControl& combo = rig.scene.root().emplace<TestValueControl>("Event choice", true);
    TestRange& range = rig.scene.root().emplace<TestRange>("Event range");
    TestToggle& toggle = rig.scene.root().emplace<TestToggle>("Event toggle");
};

/// Releases a COM interface at the end of a scope; the module's own ComRef is move-only and lives
/// in a private header, so the tests keep a small one of their own.
template <class T>
struct Hold {
    T* ptr = nullptr;
    ~Hold() {
        if (ptr != nullptr) {
            ptr->Release();
        }
    }
    Hold() = default;
    explicit Hold(T* p) : ptr(p) {}
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
    T** put() { return &ptr; }
    T* operator->() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
};

/// The root, as IRawElementProviderSimple.
///
/// The provider tree is driven directly here, which is what lets these tests check every answer a
/// client would ask for without a screen reader running. The message path is covered separately:
/// one test sends the real WM_GETOBJECT, and one drives a real UI Automation client end to end.
[[nodiscard]] IRawElementProviderSimple* asSimple(IUnknown* unknown) {
    if (unknown == nullptr) {
        return nullptr;
    }
    IRawElementProviderSimple* provider = nullptr;
    if (FAILED(unknown->QueryInterface(__uuidof(IRawElementProviderSimple), reinterpret_cast<void**>(&provider)))) {
        unknown->Release();
        return nullptr;
    }
    unknown->Release();
    return provider;
}

[[nodiscard]] std::string nameOf(IRawElementProviderSimple& provider) {
    VARIANT value;
    VariantInit(&value);
    if (FAILED(provider.GetPropertyValue(UIA_NamePropertyId, &value)) || value.vt != VT_BSTR) {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, value.bstrVal, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(length > 1 ? length - 1 : 0), '\0');
    if (length > 1) {
        WideCharToMultiByte(CP_UTF8, 0, value.bstrVal, -1, out.data(), length, nullptr, nullptr);
    }
    VariantClear(&value);
    return out;
}

[[nodiscard]] long controlTypeOf(IRawElementProviderSimple& provider) {
    VARIANT value;
    VariantInit(&value);
    if (FAILED(provider.GetPropertyValue(UIA_ControlTypePropertyId, &value)) || value.vt != VT_I4) {
        return 0;
    }
    const long type = value.lVal;
    VariantClear(&value);
    return type;
}

[[nodiscard]] std::vector<long> runtimeIdentity(IRawElementProviderFragment& fragment) {
    SAFEARRAY* id = nullptr;
    if (FAILED(fragment.GetRuntimeId(&id)) || id == nullptr) {
        return {};
    }
    std::vector<long> values;
    LONG lower = 0, upper = -1;
    if (SUCCEEDED(SafeArrayGetLBound(id, 1, &lower)) && SUCCEEDED(SafeArrayGetUBound(id, 1, &upper))) {
        for (LONG i = lower; i <= upper && values.size() < 8; ++i) {
            long value = 0;
            if (FAILED(SafeArrayGetElement(id, &i, &value))) {
                values.clear();
                break;
            }
            values.push_back(value);
        }
    }
    SafeArrayDestroy(id);
    return values;
}

/// Walks the fragment tree depth-first, collecting the accessible names, as a client's tree walker
/// does. Bounded so a defect in Navigate cannot hang the suite.
void collectNames(IRawElementProviderFragment& from, std::vector<std::string>& out, int depth = 0) {
    if (depth > 8 || out.size() > 64) {
        return;
    }
    Hold<IRawElementProviderFragment> child;
    if (FAILED(from.Navigate(NavigateDirection_FirstChild, child.put())) || !child) {
        return;
    }
    while (child) {
        Hold<IRawElementProviderSimple> simple;
        if (SUCCEEDED(child->QueryInterface(__uuidof(IRawElementProviderSimple), reinterpret_cast<void**>(simple.put())))) {
            out.push_back(nameOf(*simple.ptr));
        }
        collectNames(*child.ptr, out, depth + 1);
        Hold<IRawElementProviderFragment> next;
        if (FAILED(child->Navigate(NavigateDirection_NextSibling, next.put()))) {
            return;
        }
        child.ptr->Release();
        child.ptr = next.ptr;
        next.ptr = nullptr;
    }
}

/// The range pattern of the first node named `want`, found the way a client's tree walker finds it;
/// null if there is none. Bounded like collectNames.
[[nodiscard]] IRangeValueProvider* rangeNamed(IRawElementProviderFragment& from, const std::string& want, int depth = 0) {
    if (depth > 8) {
        return nullptr;
    }
    Hold<IRawElementProviderFragment> child;
    if (FAILED(from.Navigate(NavigateDirection_FirstChild, child.put())) || !child) {
        return nullptr;
    }
    while (child) {
        Hold<IRawElementProviderSimple> simple;
        if (SUCCEEDED(child->QueryInterface(__uuidof(IRawElementProviderSimple), reinterpret_cast<void**>(simple.put()))) &&
            nameOf(*simple.ptr) == want) {
            Hold<IUnknown> pattern;
            IRangeValueProvider* range = nullptr;
            if (SUCCEEDED(simple->GetPatternProvider(UIA_RangeValuePatternId, pattern.put())) && pattern &&
                SUCCEEDED(pattern->QueryInterface(__uuidof(IRangeValueProvider), reinterpret_cast<void**>(&range)))) {
                return range;
            }
        }
        if (IRangeValueProvider* deeper = rangeNamed(*child.ptr, want, depth + 1); deeper != nullptr) {
            return deeper;
        }
        Hold<IRawElementProviderFragment> next;
        if (FAILED(child->Navigate(NavigateDirection_NextSibling, next.put()))) {
            return nullptr;
        }
        child.ptr->Release();
        child.ptr = next.ptr;
        next.ptr = nullptr;
    }
    return nullptr;
}

} // namespace

// The large change UI Automation advertises is what the control's Page key moves. The bridge used to
// say ten small steps whatever the control, which on a stepped control is ten positions: on a
// seven-position control, more than the whole range, while Page Up moves one. This drives a real
// ui::Knob (the tests may use the widgets even though the module may not), because the contract is
// between the key and the pattern.
KEEL_TEST(win32_accessibility_large_change_is_what_the_page_key_moves) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    Knob& knob = rig.scene.root().emplace<Knob>("Seed");
    rig.window->renderFrame(true);
    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragment> fragment;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragment), reinterpret_cast<void**>(fragment.put()))));
    Hold<IRangeValueProvider> range(rangeNamed(*fragment.ptr, "Seed"));
    KEEL_REQUIRE(range);

    struct Case {
        std::uint32_t steps; ///< 0: continuous
        float step;          ///< 0: the default
        float from;          ///< normalized
    };
    for (const Case c : {Case{0, 0.0f, 0.5f}, Case{5, 0.0f, 0.5f}, Case{7, 0.0f, 2.0f / 6.0f}, Case{1024, 1.0f / 1023.0f, 2.0f / 1023.0f}}) {
        knob.setSteps(c.steps);
        if (c.step > 0.0f) {
            knob.setStep(c.step);
        }
        knob.setValue(c.from);
        double large = 0.0;
        double smallChange = 0.0; // not `small`: rpcndr.h defines that as a macro
        KEEL_REQUIRE(SUCCEEDED(range->get_LargeChange(&large)));
        KEEL_REQUIRE(SUCCEEDED(range->get_SmallChange(&smallChange)));
        const float before = knob.value();
        rig.scene.setFocus(&knob);
        KeyEvent page;
        page.kind = KeyKind::Down;
        page.key = Key::PageUp;
        rig.scene.key(page);
        const double moved = static_cast<double>(knob.value() - before);
        std::printf("%u positions: large change %.6f, small %.6f, Page Up moved %.6f\n", c.steps, large, smallChange, moved);
        KEEL_CHECK_NEAR(large, moved, 1e-5);
    }
    // Every parameter the binder attaches carries a plain range, and then the large change is in the
    // parameter's units, measured where the control stands, as the small change is: through a curve
    // (plain = 100 v^2) one page is worth more near the top; clamped to the end (from 0.95 Page Up
    // moves to 1, not 1.05); nothing at the top, where Page Up moves nothing; and on a stepped
    // control whole positions (50 positions over 0..49: five, where one Increment is one).
    struct PlainCase {
        std::uint32_t steps;
        float from;
        bool curved;
    };
    knob.setStep(0.0f); // the default again
    for (const PlainCase c : {PlainCase{0, 0.5f, true}, PlainCase{0, 0.95f, true}, PlainCase{0, 1.0f, true}, PlainCase{50, 10.0f / 49.0f, false}}) {
        knob.setSteps(c.steps);
        RangeControl::PlainRange plain;
        if (c.curved) {
            plain.minimum = 0.0f;
            plain.maximum = 100.0f;
            plain.toPlain = [](float v) { return 100.0f * v * v; };
            plain.toNormalized = [](float p) { return std::sqrt((p > 0.0f ? p : 0.0f) / 100.0f); };
        } else {
            plain.minimum = 0.0f;
            plain.maximum = 49.0f;
            plain.toPlain = [](float v) { return v * 49.0f; };
            plain.toNormalized = [](float p) { return p / 49.0f; };
        }
        const auto toPlain = plain.toPlain;
        knob.setPlainRange(std::move(plain));
        knob.setValue(c.from);
        double large = 0.0;
        KEEL_REQUIRE(SUCCEEDED(range->get_LargeChange(&large)));
        const float before = toPlain(knob.value());
        rig.scene.setFocus(&knob);
        KeyEvent page;
        page.kind = KeyKind::Down;
        page.key = Key::PageUp;
        rig.scene.key(page);
        const double moved = static_cast<double>(toPlain(knob.value()) - before);
        std::printf("plain range, %u positions from %.4f: large change %.6f, Page Up moved %.6f\n", c.steps, static_cast<double>(c.from), large,
                    moved);
        KEEL_CHECK_NEAR(large, moved, 1e-3);
    }
    // An element that does not say what its page moves still gets ten small steps: the stand-in
    // knob's step is 0.05.
    Hold<IRangeValueProvider> standIn(rangeNamed(*fragment.ptr, "Cutoff"));
    KEEL_REQUIRE(standIn);
    double standInLarge = 0.0;
    KEEL_REQUIRE(SUCCEEDED(standIn->get_LargeChange(&standInLarge)));
    KEEL_CHECK_NEAR(standInLarge, 0.5, 1e-6);
}

namespace {

/// The smallest server-side provider there is, written here without the bridge: a name and nothing
/// else. It belongs to the Sentinel below.
class SentinelProvider final : public IRawElementProviderSimple {
public:
    static constexpr const wchar_t* kName = L"Keel accessibility sentinel";

    explicit SentinelProvider(HWND hwnd) noexcept : hwnd_(hwnd) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IRawElementProviderSimple)) {
            *out = static_cast<IRawElementProviderSimple*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(refs_.fetch_add(1) + 1); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = refs_.fetch_sub(1) - 1;
        if (left == 0) {
            delete this; // UI Automation may hold it past the window: the last reference frees it
        }
        return static_cast<ULONG>(left);
    }
    HRESULT STDMETHODCALLTYPE get_ProviderOptions(ProviderOptions* options) override {
        if (options == nullptr) {
            return E_POINTER;
        }
        *options = static_cast<ProviderOptions>(ProviderOptions_ServerSideProvider | ProviderOptions_UseComThreading);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPatternProvider(PATTERNID, IUnknown** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        *out = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPropertyValue(PROPERTYID id, VARIANT* out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        VariantInit(out);
        if (id == UIA_NamePropertyId) {
            out->vt = VT_BSTR;
            out->bstrVal = SysAllocString(name_.c_str());
        }
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE get_HostRawElementProvider(IRawElementProviderSimple** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        return UiaHostProviderFromHwnd(hwnd_, out);
    }
    HRESULT emitTestName() {
        name_ = L"Native event delivery control";
        VARIANT before;
        VARIANT after;
        VariantInit(&before);
        VariantInit(&after);
        after.vt = VT_BSTR;
        after.bstrVal = SysAllocString(name_.c_str());
        if (after.bstrVal == nullptr) {
            return E_OUTOFMEMORY;
        }
        const HRESULT result = UiaRaiseAutomationPropertyChangedEvent(this, UIA_NamePropertyId, before, after);
        VariantClear(&after);
        return result;
    }

private:
    ~SentinelProvider() = default;
    HWND hwnd_;
    std::wstring name_ = kName;
    std::atomic<long> refs_{1};
};

/// The machine's UI Automation, asked about a window that is not Keel's: a hidden popup whose
/// WM_GETOBJECT hands over the SentinelProvider. The tests that go through UI Automation's own
/// machinery ask it first. When it refuses the sentinel as well, UI Automation is not answering in
/// this session, and they say so and skip instead of failing: a sentinel refused shows the failure
/// is the machine's, and a sentinel recognised with Keel's window refused still fails as Keel's.
/// Why it exists: on 2026-09-25 from about 16:41 and on 2026-09-27 from about 19:55,
/// UiaHasServerSideProvider refused Keel windows that answered WM_GETOBJECT with a provider, and a
/// client saw only the default proxy's children - in more than one session's builds at once, in
/// binaries that had just passed, and it cleared by itself. Each time it voided a four-leg gate:
/// the framework's own, and Virtual Theremin's while every theremin suite passed. The cause is NOT
/// established.
class Sentinel {
public:
    Sentinel() {
        static const ATOM kClass = [] {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &Sentinel::proc;
            wc.hInstance = GetModuleHandleW(nullptr);
            wc.lpszClassName = L"KeelAccessibilitySentinel";
            return RegisterClassExW(&wc);
        }();
        if (kClass != 0) {
            hwnd_ = CreateWindowExW(0, L"KeelAccessibilitySentinel", L"sentinel window title", WS_POPUP, 0, 0, 16, 16,
                                    nullptr, nullptr, GetModuleHandleW(nullptr), this);
        }
        if (hwnd_ != nullptr) {
            provider_ = new SentinelProvider(hwnd_);
        }
    }
    ~Sentinel() {
        if (hwnd_ != nullptr) {
            DestroyWindow(hwnd_);
        }
        if (provider_ != nullptr) {
            static_cast<void>(UiaDisconnectProvider(provider_));
            provider_->Release();
        }
    }
    Sentinel(const Sentinel&) = delete;
    Sentinel& operator=(const Sentinel&) = delete;

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    /// Whether UI Automation recognises this window's server-side provider.
    [[nodiscard]] bool recognised() const noexcept { return hwnd_ != nullptr && UiaHasServerSideProvider(hwnd_) != FALSE; }
    HRESULT emitTestName() { return provider_ != nullptr ? provider_->emitTestName() : E_FAIL; }

private:
    static LRESULT CALLBACK proc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* self = reinterpret_cast<Sentinel*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (message == WM_GETOBJECT && static_cast<LONG>(lParam) == UiaRootObjectId && self != nullptr &&
            self->provider_ != nullptr) {
            return UiaReturnRawElementProvider(hwnd, wParam, lParam, self->provider_);
        }
        if (message == WM_DESTROY) {
            static_cast<void>(UiaReturnRawElementProvider(hwnd, 0, 0, nullptr));
        }
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }

    HWND hwnd_ = nullptr;
    SentinelProvider* provider_ = nullptr;
};

} // namespace

KEEL_TEST(win32_accessibility_answers_ui_automation_at_the_window) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    // The window advertises a server-side provider, which is what a client looks for before it
    // asks, and it is the whole of the WM_GETOBJECT wiring that can be checked without a screen
    // reader attached: UiaHasServerSideProvider goes through the same message. Asked only when UI
    // Automation recognises the sentinel's provider; the direct checks below run either way.
    const Sentinel sentinel;
    if (sentinel.recognised()) {
        KEEL_CHECK(platform::detail::accessibilityAvailable(rig.hwnd()));
    } else {
        std::printf("    UI Automation refused a plain sentinel window's provider as well: it is not answering in this "
                    "session, so whether it recognises Keel's cannot be asked now (the direct checks still run)\n");
    }

    // The window really does hand a provider over: measured, not assumed. What comes back is UI
    // Automation's own marshalled reply, which only a UI Automation client can decode - oleacc's
    // ObjectFromLresult understands the older accessibility objects and not this one, so a client
    // uses IUIAutomation::ElementFromHandle (below) rather than unpacking the reply itself.
    const LRESULT reply = SendMessageW(rig.hwnd(), WM_GETOBJECT, 0, static_cast<LPARAM>(UiaRootObjectId));
    KEEL_CHECK(reply != 0);
    // An older client asking for the accessibility object a Keel window does not offer is left to
    // the default window procedure, exactly as before this bridge existed.
    KEEL_CHECK_EQ(SendMessageW(rig.hwnd(), WM_GETOBJECT, 0, static_cast<LPARAM>(OBJID_CLIENT)), LRESULT{0});

    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);

    // A server-side provider that respects COM threading: on the single-threaded apartment the
    // window establishes, that is what keeps every call on the thread that owns the scene.
    ProviderOptions options{};
    KEEL_REQUIRE(SUCCEEDED(root->get_ProviderOptions(&options)));
    KEEL_CHECK((options & ProviderOptions_ServerSideProvider) != 0);
    KEEL_CHECK((options & ProviderOptions_UseComThreading) != 0);

    // The root is hosted in the window, so it hands back the window's own provider and returns a
    // null runtime id: both are what tell UI Automation to take the window's identity for it.
    Hold<IRawElementProviderSimple> host;
    KEEL_REQUIRE(SUCCEEDED(root->get_HostRawElementProvider(host.put())));
    KEEL_CHECK(host);

    Hold<IRawElementProviderFragment> fragment;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragment),
                                                reinterpret_cast<void**>(fragment.put()))));
    SAFEARRAY* runtimeId = nullptr;
    KEEL_REQUIRE(SUCCEEDED(fragment->GetRuntimeId(&runtimeId)));
    KEEL_CHECK(runtimeId == nullptr);

    // And it is a fragment root: the two questions only a root answers.
    Hold<IRawElementProviderFragmentRoot> asRoot;
    KEEL_CHECK(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragmentRoot),
                                              reinterpret_cast<void**>(asRoot.put()))));
    KEEL_CHECK(asRoot);
}

KEEL_TEST(win32_accessibility_walks_the_tree_a_client_would_walk) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true); // a layout, so everything has bounds to report
    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragment> fragment;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragment),
                                                reinterpret_cast<void**>(fragment.put()))));

    std::vector<std::string> names;
    collectNames(*fragment.ptr, names);
    const auto found = [&names](const std::string& want) {
        for (const std::string& name : names) {
            if (name == want) {
                return true;
            }
        }
        return false;
    };
    KEEL_CHECK(found("Run"));    // the button
    KEEL_CHECK(found("Loop"));   // the toggle
    KEEL_CHECK(found("Cutoff")); // the knob
    KEEL_CHECK(found("Init"));   // a row of the list, which is an item and not an element
    KEEL_CHECK(found("Pad"));

    // Every child of the root knows the way back to it, which is how a client climbs.
    Hold<IRawElementProviderFragment> first;
    KEEL_REQUIRE(SUCCEEDED(fragment->Navigate(NavigateDirection_FirstChild, first.put())));
    KEEL_REQUIRE(first);
    Hold<IRawElementProviderFragmentRoot> itsRoot;
    KEEL_REQUIRE(SUCCEEDED(first->get_FragmentRoot(itsRoot.put())));
    KEEL_CHECK(itsRoot);
    // A non-root fragment has a runtime id of its own, and it is stable across two asks.
    SAFEARRAY* once = nullptr;
    SAFEARRAY* twice = nullptr;
    KEEL_REQUIRE(SUCCEEDED(first->GetRuntimeId(&once)));
    KEEL_REQUIRE(SUCCEEDED(first->GetRuntimeId(&twice)));
    KEEL_REQUIRE(once != nullptr);
    KEEL_REQUIRE(twice != nullptr);
    LONG lower = 0;
    LONG upper = 0;
    SafeArrayGetLBound(once, 1, &lower);
    SafeArrayGetUBound(once, 1, &upper);
    KEEL_CHECK_EQ(upper - lower + 1, LONG{3}); // append-marker, slot, generation
    long marker = 0;
    SafeArrayGetElement(once, &lower, &marker);
    KEEL_CHECK_EQ(marker, static_cast<long>(UiaAppendRuntimeId));
    for (LONG i = lower; i <= upper; ++i) {
        long a = 0;
        long b = 0;
        SafeArrayGetElement(once, &i, &a);
        SafeArrayGetElement(twice, &i, &b);
        KEEL_CHECK_EQ(a, b);
    }
    SafeArrayDestroy(once);
    SafeArrayDestroy(twice);
}

KEEL_TEST(win32_accessibility_maps_roles_and_patterns_onto_the_platform) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true);
    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragmentRoot> asRoot;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragmentRoot),
                                                reinterpret_cast<void**>(asRoot.put()))));

    // A point over the knob reports the knob, which is how a client following the pointer works.
    const Rect bounds = rig.knob->sceneBounds();
    POINT centre{static_cast<LONG>(bounds.center().x * rig.window->scale()),
                 static_cast<LONG>(bounds.center().y * rig.window->scale())};
    ClientToScreen(rig.hwnd(), &centre);
    Hold<IRawElementProviderFragment> atPoint;
    KEEL_REQUIRE(SUCCEEDED(asRoot->ElementProviderFromPoint(static_cast<double>(centre.x),
                                                            static_cast<double>(centre.y), atPoint.put())));
    KEEL_REQUIRE(atPoint);
    Hold<IRawElementProviderSimple> knob;
    KEEL_REQUIRE(SUCCEEDED(atPoint->QueryInterface(__uuidof(IRawElementProviderSimple),
                                                   reinterpret_cast<void**>(knob.put()))));
    KEEL_CHECK(nameOf(*knob.ptr) == "Cutoff");
    // A knob is a slider to UI Automation: there is no rotary control type, and a slider is what a
    // screen reader already knows how to announce and step.
    KEEL_CHECK_EQ(controlTypeOf(*knob.ptr), static_cast<long>(UIA_SliderControlTypeId));

    // It offers the range pattern, and the pattern reads what the control reads.
    Hold<IUnknown> pattern;
    KEEL_REQUIRE(SUCCEEDED(knob->GetPatternProvider(UIA_RangeValuePatternId, pattern.put())));
    KEEL_REQUIRE(pattern);
    Hold<IRangeValueProvider> range;
    KEEL_REQUIRE(SUCCEEDED(pattern->QueryInterface(__uuidof(IRangeValueProvider),
                                                   reinterpret_cast<void**>(range.put()))));
    double value = 0.0;
    double minimum = 0.0;
    double maximum = 0.0;
    BOOL readOnly = TRUE;
    KEEL_REQUIRE(SUCCEEDED(range->get_Value(&value)));
    KEEL_REQUIRE(SUCCEEDED(range->get_Minimum(&minimum)));
    KEEL_REQUIRE(SUCCEEDED(range->get_Maximum(&maximum)));
    KEEL_REQUIRE(SUCCEEDED(range->get_IsReadOnly(&readOnly)));
    KEEL_CHECK_NEAR(static_cast<float>(value), 0.5f, 1e-5f);
    KEEL_CHECK_NEAR(static_cast<float>(minimum), 0.0f, 1e-5f);
    KEEL_CHECK_NEAR(static_cast<float>(maximum), 1.0f, 1e-5f);
    KEEL_CHECK(readOnly == FALSE);

    // And setting through it moves the control, which is the whole point of the bridge.
    KEEL_REQUIRE(SUCCEEDED(range->SetValue(0.25)));
    KEEL_CHECK_NEAR(rig.knob->value, 0.25f, 1e-5f);

    // And a client can read the value as the text the person is shown, which is what a screen
    // reader announces: a bare number out of a range says far less than "0.5" plus its units.
    Hold<IUnknown> valuePattern;
    KEEL_REQUIRE(SUCCEEDED(knob->GetPatternProvider(UIA_ValuePatternId, valuePattern.put())));
    KEEL_REQUIRE(valuePattern);
    Hold<IValueProvider> asValue;
    KEEL_REQUIRE(SUCCEEDED(valuePattern->QueryInterface(__uuidof(IValueProvider),
                                                        reinterpret_cast<void**>(asValue.put()))));
    BSTR text = nullptr;
    KEEL_REQUIRE(SUCCEEDED(asValue->get_Value(&text)));
    KEEL_CHECK(text != nullptr);
    SysFreeString(text);
    BOOL textReadOnly = FALSE;
    KEEL_REQUIRE(SUCCEEDED(asValue->get_IsReadOnly(&textReadOnly)));
    KEEL_CHECK(textReadOnly == FALSE); // it takes a value, just not as text

    // The knob does not pretend to be pressable: a pattern it never advertised comes back empty
    // rather than as an object that fails when used.
    Hold<IUnknown> invoke;
    KEEL_REQUIRE(SUCCEEDED(knob->GetPatternProvider(UIA_InvokePatternId, invoke.put())));
    KEEL_CHECK_FALSE(invoke);
}

KEEL_TEST(win32_accessibility_invokes_and_toggles_through_the_patterns) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true);
    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragmentRoot> asRoot;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragmentRoot),
                                                reinterpret_cast<void**>(asRoot.put()))));

    const auto providerAt = [&](const Rect& bounds, Hold<IRawElementProviderSimple>& out) {
        POINT p{static_cast<LONG>(bounds.center().x * rig.window->scale()),
                static_cast<LONG>(bounds.center().y * rig.window->scale())};
        ClientToScreen(rig.hwnd(), &p);
        Hold<IRawElementProviderFragment> fragment;
        if (FAILED(asRoot->ElementProviderFromPoint(static_cast<double>(p.x), static_cast<double>(p.y),
                                                    fragment.put())) ||
            !fragment) {
            return false;
        }
        return SUCCEEDED(fragment->QueryInterface(__uuidof(IRawElementProviderSimple),
                                                  reinterpret_cast<void**>(out.put())));
    };

    Hold<IRawElementProviderSimple> button;
    KEEL_REQUIRE(providerAt(rig.button->sceneBounds(), button));
    KEEL_CHECK_EQ(controlTypeOf(*button.ptr), static_cast<long>(UIA_ButtonControlTypeId));
    Hold<IUnknown> pattern;
    KEEL_REQUIRE(SUCCEEDED(button->GetPatternProvider(UIA_InvokePatternId, pattern.put())));
    KEEL_REQUIRE(pattern);
    Hold<IInvokeProvider> invoke;
    KEEL_REQUIRE(SUCCEEDED(pattern->QueryInterface(__uuidof(IInvokeProvider), reinterpret_cast<void**>(invoke.put()))));
    KEEL_REQUIRE(SUCCEEDED(invoke->Invoke()));
    KEEL_CHECK_EQ(rig.button->presses, 1);

    Hold<IRawElementProviderSimple> toggle;
    KEEL_REQUIRE(providerAt(rig.toggle->sceneBounds(), toggle));
    KEEL_CHECK_EQ(controlTypeOf(*toggle.ptr), static_cast<long>(UIA_CheckBoxControlTypeId));
    Hold<IUnknown> togglePattern;
    KEEL_REQUIRE(SUCCEEDED(toggle->GetPatternProvider(UIA_TogglePatternId, togglePattern.put())));
    KEEL_REQUIRE(togglePattern);
    Hold<IToggleProvider> flip;
    KEEL_REQUIRE(SUCCEEDED(togglePattern->QueryInterface(__uuidof(IToggleProvider),
                                                         reinterpret_cast<void**>(flip.put()))));
    ToggleState state = ToggleState_Indeterminate;
    KEEL_REQUIRE(SUCCEEDED(flip->get_ToggleState(&state)));
    KEEL_CHECK(state == ToggleState_Off);
    KEEL_REQUIRE(SUCCEEDED(flip->Toggle()));
    KEEL_CHECK(rig.toggle->checked);
    KEEL_REQUIRE(SUCCEEDED(flip->get_ToggleState(&state)));
    KEEL_CHECK(state == ToggleState_On);
}

KEEL_TEST(win32_accessibility_retained_dropdown_collapse_dismisses_only_its_modal) {
    CollapseRig fixture;
    Rig& rig = fixture.rig;
    Dropdown& choice = fixture.choice;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragmentRoot> asRoot;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragmentRoot),
                                                reinterpret_cast<void**>(asRoot.put()))));
    const auto patternAt = [&](const Element& element, PATTERNID id, Hold<IRawElementProviderFragment>& fragment,
                               Hold<IUnknown>& pattern) {
        const Point point = element.sceneBounds().center();
        POINT p{static_cast<LONG>(point.x * rig.window->scale()), static_cast<LONG>(point.y * rig.window->scale())};
        ClientToScreen(rig.hwnd(), &p);
        Hold<IRawElementProviderSimple> simple;
        return SUCCEEDED(asRoot->ElementProviderFromPoint(static_cast<double>(p.x), static_cast<double>(p.y),
                                                          fragment.put())) &&
               fragment &&
               SUCCEEDED(fragment->QueryInterface(__uuidof(IRawElementProviderSimple),
                                                   reinterpret_cast<void**>(simple.put()))) &&
               simple && SUCCEEDED(simple->GetPatternProvider(id, pattern.put())) && pattern;
    };
    Hold<IRawElementProviderFragment> opener;
    Hold<IUnknown> collapsePattern;
    KEEL_REQUIRE(patternAt(choice, UIA_ExpandCollapsePatternId, opener, collapsePattern));
    Hold<IExpandCollapseProvider> combo;
    KEEL_REQUIRE(SUCCEEDED(collapsePattern->QueryInterface(__uuidof(IExpandCollapseProvider),
                                                           reinterpret_cast<void**>(combo.put()))));
    Hold<IRawElementProviderFragment> background;
    Hold<IUnknown> invokePattern;
    KEEL_REQUIRE(patternAt(*rig.button, UIA_InvokePatternId, background, invokePattern));
    Hold<IInvokeProvider> invoke;
    KEEL_REQUIRE(SUCCEEDED(invokePattern->QueryInterface(__uuidof(IInvokeProvider),
                                                         reinterpret_cast<void**>(invoke.put()))));
    KEEL_REQUIRE(SUCCEEDED(background->SetFocus()));
    KEEL_REQUIRE(rig.scene.focused() == rig.button);

    ExpandCollapseState state = ExpandCollapseState_LeafNode;
    KEEL_REQUIRE(SUCCEEDED(combo->get_ExpandCollapseState(&state)) && state == ExpandCollapseState_Collapsed);
    KEEL_REQUIRE(SUCCEEDED(combo->Expand()));
    rig.window->renderFrame(true);
    KEEL_REQUIRE(SUCCEEDED(combo->get_ExpandCollapseState(&state)) && state == ExpandCollapseState_Expanded);
    KEEL_REQUIRE(choice.isOpen() && choice.popup()->parent() == &rig.scene.root());
    KEEL_REQUIRE(rig.scene.modalScope() == choice.popup() && rig.scene.focused() == choice.menu());
    choice.menu()->setHighlighted(0);
    KEEL_REQUIRE(choice.menu()->highlighted() == std::optional<std::size_t>{0});

    KEEL_CHECK_EQ(invoke->Invoke(), static_cast<HRESULT>(UIA_E_INVALIDOPERATION));
    KEEL_CHECK_EQ(background->SetFocus(), static_cast<HRESULT>(UIA_E_INVALIDOPERATION));
    KEEL_CHECK_EQ(opener->SetFocus(), static_cast<HRESULT>(UIA_E_INVALIDOPERATION));
    KEEL_CHECK_EQ(rig.button->presses, 0);
    KEEL_CHECK(rig.scene.focused() == choice.menu());
    KEEL_CHECK(SUCCEEDED(combo->Collapse()));
    KEEL_CHECK(SUCCEEDED(combo->get_ExpandCollapseState(&state)) && state == ExpandCollapseState_Collapsed);
    KEEL_CHECK(!choice.isOpen() && rig.scene.modalScope() == nullptr);
    KEEL_CHECK(rig.scene.focused() == &choice);
    KEEL_CHECK(choice.selected() == 1 && choice.selectedText() == kCommittedChoice && fixture.changes == 0);

    // The background Invoke was blocked by the modal, not by a bad or disabled provider.
    if (choice.isOpen()) {
        choice.close(); // release the known-bad control only after recording the failure above
    }
    KEEL_REQUIRE(SUCCEEDED(invoke->Invoke()));
    KEEL_CHECK_EQ(rig.button->presses, 1);
}

KEEL_TEST(win32_accessibility_retained_list_row_provider_refuses_replacement_at_same_index) {
    int selections = 0;
    int activations = 0;
    std::string activated;
    Rig rig(true);
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    ListView& choices = *rig.choices;
    choices.setOnSelect([&](std::optional<std::size_t>) { ++selections; });
    choices.setOnActivate([&](std::size_t row) {
        ++activations;
        activated = choices.rows()[row].text;
    });
    rig.window->renderFrame(true);

    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragment> rootFragment;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragment),
                                               reinterpret_cast<void**>(rootFragment.put()))));
    Hold<IRawElementProviderFragment> list;
    KEEL_REQUIRE(SUCCEEDED(rootFragment->Navigate(NavigateDirection_FirstChild, list.put())));
    KEEL_REQUIRE(list);
    const auto getChoice = [&](Hold<IRawElementProviderFragment>& fragment, Hold<IRawElementProviderSimple>& simple,
                               Hold<IInvokeProvider>& invoke) {
        Hold<IRawElementProviderFragment> anchor;
        if (FAILED(list->Navigate(NavigateDirection_FirstChild, anchor.put())) || !anchor ||
            FAILED(anchor->Navigate(NavigateDirection_NextSibling, fragment.put())) || !fragment ||
            FAILED(fragment->QueryInterface(__uuidof(IRawElementProviderSimple), reinterpret_cast<void**>(simple.put()))) ||
            !simple) {
            return false;
        }
        Hold<IUnknown> pattern;
        return SUCCEEDED(simple->GetPatternProvider(UIA_InvokePatternId, pattern.put())) && pattern &&
               SUCCEEDED(pattern->QueryInterface(__uuidof(IInvokeProvider), reinterpret_cast<void**>(invoke.put()))) &&
               invoke;
    };

    Hold<IRawElementProviderFragment> oldFragment;
    Hold<IRawElementProviderSimple> oldSimple;
    Hold<IInvokeProvider> oldInvoke;
    KEEL_REQUIRE(getChoice(oldFragment, oldSimple, oldInvoke));
    KEEL_REQUIRE(nameOf(*oldSimple.ptr) == kOriginalChoice);
    const auto oldId = runtimeIdentity(*oldFragment.ptr);
    KEEL_REQUIRE(!oldId.empty());
    Hold<IUnknown> selectionPattern;
    KEEL_REQUIRE(SUCCEEDED(oldSimple->GetPatternProvider(UIA_SelectionItemPatternId, selectionPattern.put())));
    KEEL_REQUIRE(selectionPattern);
    Hold<ISelectionItemProvider> oldSelect;
    KEEL_REQUIRE(SUCCEEDED(selectionPattern->QueryInterface(__uuidof(ISelectionItemProvider),
                                                           reinterpret_cast<void**>(oldSelect.put()))));
    KEEL_REQUIRE(oldSelect);
    Hold<IUnknown> scrollPattern;
    KEEL_REQUIRE(SUCCEEDED(oldSimple->GetPatternProvider(UIA_ScrollItemPatternId, scrollPattern.put())));
    KEEL_REQUIRE(scrollPattern);
    Hold<IScrollItemProvider> oldScroll;
    KEEL_REQUIRE(SUCCEEDED(scrollPattern->QueryInterface(__uuidof(IScrollItemProvider),
                                                        reinterpret_cast<void**>(oldScroll.put()))));
    KEEL_REQUIRE(oldScroll);

    // Establish that the retained pattern is a working provider for the original row.
    KEEL_REQUIRE(SUCCEEDED(oldInvoke->Invoke()));
    KEEL_REQUIRE(activated == kOriginalChoice);
    KEEL_REQUIRE(selections == 1 && activations == 1);
    populateChoices(choices, kReplacementChoice);
    rig.window->renderFrame(true);
    KEEL_REQUIRE(choices.rowCount() == 2 && choices.rows()[1].text == kReplacementChoice);
    KEEL_REQUIRE(choices.selected() == std::optional<std::size_t>{0});

    KEEL_CHECK_EQ(oldInvoke->Invoke(), static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
    KEEL_CHECK_EQ(oldSelect->Select(), static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
    KEEL_CHECK_EQ(oldScroll->ScrollIntoView(), static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
    KEEL_CHECK_EQ(oldFragment->SetFocus(), static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
    KEEL_CHECK(choices.selected() == std::optional<std::size_t>{0});
    KEEL_CHECK_EQ(selections, 1);
    KEEL_CHECK_EQ(activations, 1);
    KEEL_CHECK(activated == kOriginalChoice);
    KEEL_CHECK(nameOf(*oldSimple.ptr).empty());
    Hold<IRawElementProviderFragment> staleParent;
    static_cast<void>(oldFragment->Navigate(NavigateDirection_Parent, staleParent.put()));
    KEEL_CHECK_FALSE(staleParent);
    Hold<IRawElementProviderSimple> staleContainer;
    static_cast<void>(oldSelect->get_SelectionContainer(staleContainer.put()));
    KEEL_CHECK_FALSE(staleContainer);
    UiaRect staleBounds{};
    KEEL_CHECK(SUCCEEDED(oldFragment->get_BoundingRectangle(&staleBounds)));
    KEEL_CHECK_EQ(staleBounds.width, 0.0);

    // A fresh provider at the identical ordinal names, identifies and invokes the replacement.
    Hold<IRawElementProviderFragment> freshFragment;
    Hold<IRawElementProviderSimple> freshSimple;
    Hold<IInvokeProvider> freshInvoke;
    KEEL_REQUIRE(getChoice(freshFragment, freshSimple, freshInvoke));
    KEEL_REQUIRE(nameOf(*freshSimple.ptr) == kReplacementChoice);
    const auto freshId = runtimeIdentity(*freshFragment.ptr);
    KEEL_CHECK(!freshId.empty() && freshId != oldId);
    KEEL_REQUIRE(SUCCEEDED(freshInvoke->Invoke()));
    KEEL_CHECK(choices.selected() == std::optional<std::size_t>{1});
    KEEL_CHECK_EQ(selections, 2);
    KEEL_CHECK_EQ(activations, 2);
    KEEL_CHECK(activated == kReplacementChoice);
}

KEEL_TEST(win32_accessibility_survives_the_window_going_away_under_a_client) {
    // The case this design exists for: a host destroys a plug-in's editor while a screen reader is
    // still holding providers. Nothing may crash, and every answer must be a refusal.
    Hold<IRawElementProviderSimple> root;
    Hold<IRawElementProviderFragment> child;
    {
        Rig rig;
        if (!rig.ready()) {
            KEEL_SKIP("no window (no renderer on this machine)");
        }
        rig.window->renderFrame(true);
        root.ptr = asSimple(rig.rootProvider());
        KEEL_REQUIRE(root);
        Hold<IRawElementProviderFragment> fragment;
        KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragment),
                                                    reinterpret_cast<void**>(fragment.put()))));
        KEEL_REQUIRE(SUCCEEDED(fragment->Navigate(NavigateDirection_FirstChild, child.put())));
        KEEL_REQUIRE(child);
        Hold<IRawElementProviderSimple> simple;
        KEEL_REQUIRE(SUCCEEDED(child->QueryInterface(__uuidof(IRawElementProviderSimple),
                                                     reinterpret_cast<void**>(simple.put()))));
        KEEL_CHECK_FALSE(nameOf(*simple.ptr).empty());
    }
    // The window and its scene are gone; the client's pointers are not.
    Hold<IRawElementProviderSimple> simple;
    KEEL_REQUIRE(SUCCEEDED(child->QueryInterface(__uuidof(IRawElementProviderSimple),
                                                 reinterpret_cast<void**>(simple.put()))));
    KEEL_CHECK(nameOf(*simple.ptr).empty()); // nothing to say, rather than a crash
    UiaRect bounds{1.0, 1.0, 1.0, 1.0};
    KEEL_CHECK(SUCCEEDED(child->get_BoundingRectangle(&bounds)));
    KEEL_CHECK_EQ(bounds.width, 0.0);
    Hold<IRawElementProviderFragment> nothing;
    KEEL_CHECK(SUCCEEDED(child->Navigate(NavigateDirection_Parent, nothing.put())));
    KEEL_CHECK_FALSE(nothing);
    // And acting on it is refused with the code that means "this element has gone".
    Hold<IUnknown> pattern;
    KEEL_CHECK(SUCCEEDED(simple->GetPatternProvider(UIA_InvokePatternId, pattern.put())));
    KEEL_CHECK_FALSE(pattern);
    KEEL_CHECK_EQ(child->SetFocus(), static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
}

namespace {

/// What a screen reader is: another thread asking, while the thread that owns the scene answers.
/// A client must not run on the provider's own thread - UI Automation says so, and it is why the
/// first draft of this test failed at FindAll - so this one behaves like the real thing, and the
/// test's own thread pumps messages so COM can marshal each question across.
enum class RowPhase { Starting, Held, Replaced, StaleInvoked, EffectsObserved };

struct RetainedRowProbe {
    std::atomic<RowPhase> phase{RowPhase::Starting};
    bool acquiredOriginal = false;
    bool acquiredReplacement = false;
    HRESULT staleResult = E_FAIL;
    HRESULT freshResult = E_FAIL;
};

enum class CollapsePhase { Running, Returned, Observed };

struct CollapseClientProbe {
    std::atomic<CollapsePhase> phase{CollapsePhase::Running};
    bool acquired = false;
    bool initiallyClosed = false;
    bool opened = false;
    HRESULT unrelated = E_FAIL;
    HRESULT collapse = E_FAIL;
    bool closed = false;
    bool valuePreserved = false;
    bool backgroundReleased = false;
};

struct ClientProbe {
    HWND hwnd = nullptr;
    HWND sentinel = nullptr;               ///< a Sentinel's window, asked first
    std::atomic<bool> sentinelSeen{false}; ///< UI Automation answered with the sentinel's own provider
    std::atomic<bool> done{false};
    std::atomic<bool> reached{false};
    std::atomic<bool> sawKnob{false};
    std::atomic<bool> moved{false};
    std::atomic<bool> unavailable{false};
    std::atomic<long> controlType{0};
    std::atomic<int> descendants{0};
    RetainedRowProbe* rows = nullptr;
    CollapseClientProbe* collapse = nullptr;
};

[[nodiscard]] bool findNamedClientElement(IUIAutomation& automation, IUIAutomationElement& window,
                                          std::string_view name, Hold<IUIAutomationElement>& element) {
    const std::wstring wide(name.begin(), name.end());
    VARIANT text;
    VariantInit(&text);
    text.vt = VT_BSTR;
    text.bstrVal = SysAllocString(wide.c_str());
    Hold<IUIAutomationCondition> condition;
    const HRESULT created = text.bstrVal != nullptr
                                ? automation.CreatePropertyCondition(UIA_NamePropertyId, text, condition.put())
                                : E_OUTOFMEMORY;
    VariantClear(&text);
    return SUCCEEDED(created) && condition &&
           SUCCEEDED(window.FindFirst(TreeScope_Descendants, condition.ptr, element.put())) && element;
}

[[nodiscard]] bool findInvoke(IUIAutomation& automation, IUIAutomationElement& window, std::string_view name,
                              Hold<IUIAutomationInvokePattern>& invoke) {
    Hold<IUIAutomationElement> row;
    return findNamedClientElement(automation, window, name, row) &&
           SUCCEEDED(row->GetCurrentPatternAs(UIA_InvokePatternId, __uuidof(IUIAutomationInvokePattern),
                                              reinterpret_cast<void**>(invoke.put()))) &&
           invoke;
}

void probeRetainedRow(IUIAutomation& automation, IUIAutomationElement& window, RetainedRowProbe& probe) {
    Hold<IUIAutomationInvokePattern> oldInvoke;
    probe.acquiredOriginal = findInvoke(automation, window, kOriginalChoice, oldInvoke);
    if (!probe.acquiredOriginal) {
        return;
    }
    const auto waitFor = [&](RowPhase phase) {
        const double deadline = platform::now() + 8.0;
        while (probe.phase.load(std::memory_order_acquire) != phase && platform::now() < deadline) {
            Sleep(1);
        }
        return probe.phase.load(std::memory_order_acquire) == phase;
    };
    probe.phase.store(RowPhase::Held, std::memory_order_release);
    if (!waitFor(RowPhase::Replaced)) {
        return;
    }
    probe.staleResult = oldInvoke->Invoke();
    probe.phase.store(RowPhase::StaleInvoked, std::memory_order_release);
    if (!waitFor(RowPhase::EffectsObserved)) {
        return;
    }
    Hold<IUIAutomationInvokePattern> freshInvoke;
    probe.acquiredReplacement = findInvoke(automation, window, kReplacementChoice, freshInvoke);
    if (probe.acquiredReplacement) {
        probe.freshResult = freshInvoke->Invoke();
    }
}

void probeCollapse(IUIAutomation& automation, IUIAutomationElement& window, CollapseClientProbe& probe) {
    Hold<IUIAutomationElement> opener;
    Hold<IUIAutomationExpandCollapsePattern> combo;
    Hold<IUIAutomationValuePattern> value;
    Hold<IUIAutomationInvokePattern> background;
    if (!findNamedClientElement(automation, window, kCollapseDropdown, opener) ||
        FAILED(opener->GetCurrentPatternAs(UIA_ExpandCollapsePatternId, __uuidof(IUIAutomationExpandCollapsePattern),
                                           reinterpret_cast<void**>(combo.put()))) ||
        !combo || FAILED(opener->GetCurrentPatternAs(UIA_ValuePatternId, __uuidof(IUIAutomationValuePattern),
                                                     reinterpret_cast<void**>(value.put()))) ||
        !value || !findInvoke(automation, window, "Run", background)) {
        return;
    }
    probe.acquired = true;
    const auto committed = [&]() {
        BSTR text = nullptr;
        const HRESULT status = value->get_CurrentValue(&text);
        const std::wstring result = SUCCEEDED(status) && text != nullptr ? std::wstring(text) : std::wstring();
        SysFreeString(text);
        return result;
    };
    const std::wstring before = committed();
    ExpandCollapseState state = ExpandCollapseState_LeafNode;
    probe.initiallyClosed = SUCCEEDED(combo->get_CurrentExpandCollapseState(&state)) &&
                            state == ExpandCollapseState_Collapsed;
    probe.opened = SUCCEEDED(combo->Expand()) && SUCCEEDED(combo->get_CurrentExpandCollapseState(&state)) &&
                   state == ExpandCollapseState_Expanded;
    if (!probe.opened) {
        return;
    }
    probe.unrelated = background->Invoke();
    probe.collapse = combo->Collapse(); // keep the very pattern acquired while closed
    probe.phase.store(CollapsePhase::Returned, std::memory_order_release);
    const double deadline = platform::now() + 8.0;
    while (probe.phase.load(std::memory_order_acquire) != CollapsePhase::Observed && platform::now() < deadline) {
        Sleep(1);
    }
    if (probe.phase.load(std::memory_order_acquire) != CollapsePhase::Observed) {
        return;
    }
    probe.closed = SUCCEEDED(combo->get_CurrentExpandCollapseState(&state)) && state == ExpandCollapseState_Collapsed;
    probe.valuePreserved = !before.empty() && committed() == before;
    if (probe.closed) {
        probe.backgroundReleased = SUCCEEDED(background->Invoke());
    }
}

void clientThreadEntry(void* context) noexcept {
    auto* probe = static_cast<ClientProbe*>(context);
    // A multi-threaded apartment, which is where a client belongs: the provider is in the window's
    // single-threaded one, and COM marshals between them.
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        IUIAutomation* automation = nullptr;
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                                    reinterpret_cast<void**>(&automation))) ||
            automation == nullptr) {
            probe->unavailable.store(true, std::memory_order_release);
        } else {
            // The sentinel first: its name comes back only through its own provider. Through the
            // default proxy UI Automation falls back to, it is the window's title instead.
            IUIAutomationElement* plain = nullptr;
            if (probe->sentinel != nullptr && SUCCEEDED(automation->ElementFromHandle(probe->sentinel, &plain)) &&
                plain != nullptr) {
                BSTR name = nullptr;
                if (SUCCEEDED(plain->get_CurrentName(&name)) && name != nullptr) {
                    probe->sentinelSeen.store(std::wstring(name) == SentinelProvider::kName, std::memory_order_release);
                    SysFreeString(name);
                }
                plain->Release();
            }
            IUIAutomationElement* window = nullptr;
            if (SUCCEEDED(automation->ElementFromHandle(probe->hwnd, &window)) && window != nullptr) {
                probe->reached.store(true, std::memory_order_release);
                if (probe->rows != nullptr || probe->collapse != nullptr) {
                    if (probe->sentinelSeen.load(std::memory_order_acquire)) {
                        if (probe->rows != nullptr) {
                            probeRetainedRow(*automation, *window, *probe->rows);
                        } else {
                            probeCollapse(*automation, *window, *probe->collapse);
                        }
                    }
                    window->Release();
                    automation->Release();
                    if (SUCCEEDED(com)) {
                        CoUninitialize();
                    }
                    probe->done.store(true, std::memory_order_release);
                    return;
                }
                IUIAutomationCondition* all = nullptr;
                IUIAutomationElementArray* found = nullptr;
                if (SUCCEEDED(automation->CreateTrueCondition(&all)) &&
                    SUCCEEDED(window->FindAll(TreeScope_Descendants, all, &found)) && found != nullptr) {
                    int count = 0;
                    static_cast<void>(found->get_Length(&count));
                    probe->descendants.store(count, std::memory_order_release);
                    for (int i = 0; i < count; ++i) {
                        IUIAutomationElement* child = nullptr;
                        if (FAILED(found->GetElement(i, &child)) || child == nullptr) {
                            continue;
                        }
                        BSTR name = nullptr;
                        bool isCutoff = false;
                        if (SUCCEEDED(child->get_CurrentName(&name)) && name != nullptr) {
                            isCutoff = std::wstring(name) == L"Cutoff";
                            SysFreeString(name);
                        }
                        if (isCutoff) {
                            probe->sawKnob.store(true, std::memory_order_release);
                            CONTROLTYPEID type = 0;
                            if (SUCCEEDED(child->get_CurrentControlType(&type))) {
                                probe->controlType.store(type, std::memory_order_release);
                            }
                            IUIAutomationRangeValuePattern* range = nullptr;
                            if (SUCCEEDED(child->GetCurrentPatternAs(UIA_RangeValuePatternId,
                                                                     __uuidof(IUIAutomationRangeValuePattern),
                                                                     reinterpret_cast<void**>(&range))) &&
                                range != nullptr) {
                                probe->moved.store(SUCCEEDED(range->SetValue(0.75)), std::memory_order_release);
                                range->Release();
                            }
                        }
                        child->Release();
                    }
                    found->Release();
                }
                if (all != nullptr) {
                    all->Release();
                }
                window->Release();
            }
            automation->Release();
        }
    }
    if (SUCCEEDED(com)) {
        CoUninitialize();
    }
    probe->done.store(true, std::memory_order_release);
}

enum class NativeEventKind { Property, Automation, Structure };
enum class NativeSubscription { ControlProperty, FrameworkProperty, Selection, Structure };
struct NativeEventRecord {
    NativeEventKind kind = NativeEventKind::Property;
    NativeSubscription subscription = NativeSubscription::ControlProperty;
    int id = 0;
    VARTYPE type = VT_EMPTY;
    double number = 0.0;
    long integer = 0;
    std::wstring text;
    std::vector<long> runtime;
};
struct NativeEventStore {
    std::mutex mutex;
    std::vector<NativeEventRecord> records;
    bool overflow = false;
    bool badSender = false;
    std::vector<NativeEventRecord> snapshot() {
        const std::lock_guard lock(mutex);
        return records;
    }
};

std::vector<long> clientRuntime(IUIAutomationElement* sender) {
    SAFEARRAY* array = nullptr;
    if (sender == nullptr || FAILED(sender->GetRuntimeId(&array)) || array == nullptr) {
        return {};
    }
    std::vector<long> result;
    LONG lower = 0, upper = -1;
    if (SafeArrayGetDim(array) == 1 && SUCCEEDED(SafeArrayGetLBound(array, 1, &lower)) &&
        SUCCEEDED(SafeArrayGetUBound(array, 1, &upper)) && upper >= lower && upper - lower < 16) {
        for (LONG index = lower; index <= upper; ++index) {
            long value = 0;
            if (FAILED(SafeArrayGetElement(array, &index, &value))) {
                result.clear();
                break;
            }
            result.push_back(value);
        }
    }
    SafeArrayDestroy(array);
    return result;
}

class NativeEventHandler final : public IUIAutomationPropertyChangedEventHandler,
                                 public IUIAutomationEventHandler,
                                 public IUIAutomationStructureChangedEventHandler {
public:
    NativeEventHandler(std::shared_ptr<NativeEventStore> store, NativeSubscription subscription)
        : store_(std::move(store)), subscription_(subscription) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID id, void** out) override {
        if (out == nullptr) return E_POINTER;
        *out = nullptr;
        if (id == __uuidof(IUnknown) || id == __uuidof(IUIAutomationPropertyChangedEventHandler)) {
            *out = static_cast<IUIAutomationPropertyChangedEventHandler*>(this);
        } else if (id == __uuidof(IUIAutomationEventHandler)) {
            *out = static_cast<IUIAutomationEventHandler*>(this);
        } else if (id == __uuidof(IUIAutomationStructureChangedEventHandler)) {
            *out = static_cast<IUIAutomationStructureChangedEventHandler*>(this);
        } else {
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return refs_.fetch_add(1) + 1; }
    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG left = refs_.fetch_sub(1) - 1;
        if (left == 0) delete this;
        return left;
    }
    HRESULT STDMETHODCALLTYPE HandlePropertyChangedEvent(IUIAutomationElement* sender, PROPERTYID id,
                                                          VARIANT value) override {
        NativeEventRecord record;
        record.kind = NativeEventKind::Property;
        record.id = id;
        record.type = value.vt;
        if (value.vt == VT_BSTR && value.bstrVal != nullptr) {
            record.text.assign(value.bstrVal, SysStringLen(value.bstrVal));
        } else if (value.vt == VT_R8) {
            record.number = value.dblVal;
        } else if (value.vt == VT_I4) {
            record.integer = value.lVal;
        }
        append(sender, std::move(record));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE HandleAutomationEvent(IUIAutomationElement* sender, EVENTID id) override {
        NativeEventRecord record;
        record.kind = NativeEventKind::Automation;
        record.id = id;
        append(sender, std::move(record));
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE HandleStructureChangedEvent(IUIAutomationElement* sender, StructureChangeType type,
                                                           SAFEARRAY*) override {
        NativeEventRecord record;
        record.kind = NativeEventKind::Structure;
        record.id = static_cast<int>(type);
        append(sender, std::move(record));
        return S_OK;
    }
private:
    ~NativeEventHandler() = default;
    void append(IUIAutomationElement* sender, NativeEventRecord record) {
        // COM can marshal this query to the UI owner. Never hold the recorder lock across it.
        record.runtime = clientRuntime(sender);
        record.subscription = subscription_;
        const std::lock_guard lock(store_->mutex);
        store_->badSender = store_->badSender || record.runtime.empty();
        if (store_->records.size() >= 256) {
            store_->overflow = true;
        } else {
            store_->records.push_back(std::move(record));
        }
    }
    std::shared_ptr<NativeEventStore> store_;
    NativeSubscription subscription_;
    std::atomic<ULONG> refs_{1};
};

enum class NotificationPhase : int {
    Sentinel, FieldUnicode, FieldEmpty, ComboUnicode, Range, Toggle, Expanded, Collapsed, OldRow, FreshRow, Count
};
constexpr int kNotificationPhases = static_cast<int>(NotificationPhase::Count);
struct NativeNotificationProbe {
    HWND hwnd = nullptr, sentinel = nullptr;
    std::atomic<int> request{-1}, completed{-1};
    std::atomic<bool> done{false};
    bool unavailable = false, sentinelSeen = false, subscribed = false, unsubscribed = false;
    bool recorderClean = false, wrongKindsAbsent = false, oldRowQuiet = false, distinctRows = false, comboCoalesced = false;
    std::array<bool, kNotificationPhases> observed{};
    std::array<std::size_t, kNotificationPhases> eventCounts{};
};

bool propertyEvent(const NativeEventRecord& record, const std::vector<long>& identity, int id, VARTYPE type,
                   std::wstring_view text = {}, double number = 0.0, long integer = 0) {
    return record.kind == NativeEventKind::Property && record.runtime == identity && record.id == id &&
           record.type == type && (type != VT_BSTR || record.text == text) &&
           (type != VT_R8 || record.number == number) && (type != VT_I4 || record.integer == integer);
}

void runNativeNotificationSubscriber(IUIAutomation& automation, NativeNotificationProbe& probe) {
    Hold<IUIAutomationElement> sentinel, window, field, combo, range, toggle, list, oldRow;
    if (FAILED(automation.ElementFromHandle(probe.sentinel, sentinel.put())) || !sentinel) return;
    BSTR name = nullptr;
    if (SUCCEEDED(sentinel->get_CurrentName(&name)) && name != nullptr) {
        probe.sentinelSeen = std::wstring_view(name) == SentinelProvider::kName;
    }
    SysFreeString(name);
    if (!probe.sentinelSeen) return;
    if (FAILED(automation.ElementFromHandle(probe.hwnd, window.put())) || !window ||
        !findNamedClientElement(automation, *window.ptr, "Event text", field) ||
        !findNamedClientElement(automation, *window.ptr, "Event choice", combo) ||
        !findNamedClientElement(automation, *window.ptr, "Event range", range) ||
        !findNamedClientElement(automation, *window.ptr, "Event toggle", toggle) ||
        !findNamedClientElement(automation, *window.ptr, "Stage choice list", list) ||
        !findNamedClientElement(automation, *window.ptr, kOriginalChoice, oldRow)) return;
    const auto sentinelId = clientRuntime(sentinel.ptr), fieldId = clientRuntime(field.ptr),
               comboId = clientRuntime(combo.ptr), rangeId = clientRuntime(range.ptr),
               toggleId = clientRuntime(toggle.ptr), listId = clientRuntime(list.ptr), oldRowId = clientRuntime(oldRow.ptr);
    if (sentinelId.empty() || fieldId.empty() || comboId.empty() || rangeId.empty() || toggleId.empty() ||
        listId.empty() || oldRowId.empty()) return;
    auto store = std::make_shared<NativeEventStore>();
    auto* controlHandler = new NativeEventHandler(store, NativeSubscription::ControlProperty);
    auto* propertyHandler = new NativeEventHandler(store, NativeSubscription::FrameworkProperty);
    auto* selectionHandler = new NativeEventHandler(store, NativeSubscription::Selection);
    auto* structureHandler = new NativeEventHandler(store, NativeSubscription::Structure);
    PROPERTYID properties[]{UIA_ValueValuePropertyId, UIA_RangeValueValuePropertyId,
                            UIA_ToggleToggleStatePropertyId, UIA_ExpandCollapseExpandCollapseStatePropertyId};
    PROPERTYID controlProperty[]{UIA_NamePropertyId};
    const bool controlAdded = SUCCEEDED(automation.AddPropertyChangedEventHandlerNativeArray(
        sentinel.ptr, TreeScope_Element, nullptr, controlHandler, controlProperty, 1));
    const bool propertiesAdded = SUCCEEDED(automation.AddPropertyChangedEventHandlerNativeArray(
        window.ptr, TreeScope_Subtree, nullptr, propertyHandler, properties, 4));
    const bool selectionAdded = SUCCEEDED(automation.AddAutomationEventHandler(
        UIA_SelectionItem_ElementSelectedEventId, window.ptr, TreeScope_Subtree, nullptr, selectionHandler));
    const bool structureAdded = SUCCEEDED(automation.AddStructureChangedEventHandler(
        window.ptr, TreeScope_Subtree, nullptr, structureHandler));
    probe.subscribed = controlAdded && propertiesAdded && selectionAdded && structureAdded;
    std::vector<long> freshRowId;
    if (probe.subscribed) {
        for (int step = 0; step < kNotificationPhases; ++step) {
            const NotificationPhase phase = static_cast<NotificationPhase>(step);
            const std::size_t begin = store->snapshot().size();
            probe.request.store(step, std::memory_order_release); // subscriptions already acknowledged by Windows
            const double actionDeadline = platform::now() + 5.0;
            while (probe.completed.load(std::memory_order_acquire) != step && platform::now() < actionDeadline) Sleep(1);
            if (probe.completed.load(std::memory_order_acquire) != step) break;
            if (phase == NotificationPhase::OldRow) {
                Hold<IUIAutomationElement> fresh;
                if (findNamedClientElement(automation, *window.ptr, kReplacementChoice, fresh)) {
                    freshRowId = clientRuntime(fresh.ptr);
                    probe.distinctRows = !freshRowId.empty() && freshRowId != oldRowId;
                }
            }
            const auto matches = [&](const NativeEventRecord& event) {
                switch (phase) {
                case NotificationPhase::Sentinel:
                    return propertyEvent(event, sentinelId, UIA_NamePropertyId, VT_BSTR, L"Native event delivery control");
                case NotificationPhase::FieldUnicode:
                    return propertyEvent(event, fieldId, UIA_ValueValuePropertyId, VT_BSTR, L"Patch \u0394 \u03bb");
                case NotificationPhase::FieldEmpty:
                    return propertyEvent(event, fieldId, UIA_ValueValuePropertyId, VT_BSTR, L"");
                case NotificationPhase::ComboUnicode:
                    return propertyEvent(event, comboId, UIA_ValueValuePropertyId, VT_BSTR, L"Choice \u96ea");
                case NotificationPhase::Range:
                    return propertyEvent(event, rangeId, UIA_RangeValueValuePropertyId, VT_R8, {}, 0.75);
                case NotificationPhase::Toggle:
                    return propertyEvent(event, toggleId, UIA_ToggleToggleStatePropertyId, VT_I4, {}, 0.0, ToggleState_On);
                case NotificationPhase::Expanded:
                    return propertyEvent(event, comboId, UIA_ExpandCollapseExpandCollapseStatePropertyId,
                                         VT_I4, {}, 0.0, ExpandCollapseState_Expanded);
                case NotificationPhase::Collapsed:
                    return propertyEvent(event, comboId, UIA_ExpandCollapseExpandCollapseStatePropertyId,
                                         VT_I4, {}, 0.0, ExpandCollapseState_Collapsed);
                case NotificationPhase::OldRow:
                    return event.kind == NativeEventKind::Structure && event.runtime == listId &&
                           event.id == StructureChangeType_ChildrenInvalidated;
                case NotificationPhase::FreshRow:
                    return event.kind == NativeEventKind::Automation && event.runtime == freshRowId &&
                           event.id == UIA_SelectionItem_ElementSelectedEventId;
                case NotificationPhase::Count: break;
                }
                return false;
            };
            const double deliveryDeadline = platform::now() + (phase == NotificationPhase::OldRow ? 0.75 : 2.0);
            std::vector<NativeEventRecord> events;
            do {
                events = store->snapshot();
                probe.observed[static_cast<std::size_t>(step)] = std::any_of(events.begin() + static_cast<std::ptrdiff_t>(begin),
                                                                          events.end(), matches);
                if (probe.observed[static_cast<std::size_t>(step)] && phase != NotificationPhase::OldRow) break;
                Sleep(1);
            } while (platform::now() < deliveryDeadline);
            probe.eventCounts[static_cast<std::size_t>(step)] = events.size() - begin;
            if (phase == NotificationPhase::OldRow) {
                probe.oldRowQuiet = probe.distinctRows && std::none_of(
                    events.begin() + static_cast<std::ptrdiff_t>(begin), events.end(), [&](const NativeEventRecord& event) {
                        return event.kind == NativeEventKind::Automation && event.runtime == freshRowId &&
                               event.id == UIA_SelectionItem_ElementSelectedEventId;
                    });
            }
            // If Windows cannot deliver our independent raw control, do not run framework mutations.
            if (phase == NotificationPhase::Sentinel && !probe.observed[0]) break;
        }
    }
    // Delivery can trail the positive callback. Include a bounded quiet interval before negatives.
    if (probe.subscribed) Sleep(150);
    // Removal is serialized on this same MTA. The COM handler owns its store through any late callback.
    bool removed = true;
    if (controlAdded) removed = SUCCEEDED(automation.RemovePropertyChangedEventHandler(sentinel.ptr, controlHandler)) && removed;
    if (propertiesAdded) removed = SUCCEEDED(automation.RemovePropertyChangedEventHandler(window.ptr, propertyHandler)) && removed;
    if (selectionAdded) removed = SUCCEEDED(automation.RemoveAutomationEventHandler(
        UIA_SelectionItem_ElementSelectedEventId, window.ptr, selectionHandler)) && removed;
    if (structureAdded) removed = SUCCEEDED(automation.RemoveStructureChangedEventHandler(window.ptr, structureHandler)) && removed;
    probe.unsubscribed = removed;
    Sleep(150); // retain the callback and its owned store through an in-flight removal race
    const auto allEvents = store->snapshot();
    probe.wrongKindsAbsent = std::none_of(allEvents.begin(), allEvents.end(), [&](const NativeEventRecord& event) {
        if (event.kind != NativeEventKind::Property) return false;
        return (event.id == UIA_RangeValueValuePropertyId && (event.runtime == fieldId || event.runtime == comboId)) ||
               (event.id == UIA_ToggleToggleStatePropertyId && event.runtime != toggleId) ||
               (event.id == UIA_ExpandCollapseExpandCollapseStatePropertyId && event.runtime != comboId);
    });
    const auto comboValue = [&](const NativeEventRecord& event) {
        return event.kind == NativeEventKind::Property && event.runtime == comboId && event.id == UIA_ValueValuePropertyId;
    };
    // Preserve delivery multiplicity: one semantic queue entry need not mean exactly one UIA callback.
    probe.comboCoalesced = std::any_of(allEvents.begin(), allEvents.end(), [&](const NativeEventRecord& event) {
        return propertyEvent(event, comboId, UIA_ValueValuePropertyId, VT_BSTR, L"Choice \u96ea");
    }) && std::all_of(allEvents.begin(), allEvents.end(), [&](const NativeEventRecord& event) {
        return !comboValue(event) || propertyEvent(event, comboId, UIA_ValueValuePropertyId, VT_BSTR, L"Choice \u96ea");
    });
    for (std::size_t index = 0; index < allEvents.size(); ++index) {
        const NativeEventRecord& event = allEvents[index];
        const char* kind = event.kind == NativeEventKind::Property ? "property" :
                           event.kind == NativeEventKind::Automation ? "automation" : "structure";
        constexpr std::array<const char*, 4> registrations{"control-property", "framework-property", "selection", "structure"};
        std::printf("NATIVE_NOTIFICATION record=%zu registration=%s kind=%s id=%d vt=%u runtime=[", index,
                    registrations[static_cast<std::size_t>(event.subscription)], kind, event.id,
                    static_cast<unsigned>(event.type));
        for (std::size_t part = 0; part < event.runtime.size(); ++part) {
            std::printf("%s%ld", part == 0 ? "" : ",", event.runtime[part]);
        }
        std::printf("]");
        if (event.type == VT_BSTR) {
            std::printf(" utf16=[");
            for (std::size_t unit = 0; unit < event.text.size(); ++unit) {
                std::printf("%s%04x", unit == 0 ? "" : ",", static_cast<unsigned>(event.text[unit]));
            }
            std::printf("]");
        } else if (event.type == VT_R8) {
            std::printf(" number=%.17g", event.number);
        } else if (event.type == VT_I4) {
            std::printf(" integer=%ld", event.integer);
        }
        std::printf("\n");
    }
    {
        const std::lock_guard lock(store->mutex);
        probe.recorderClean = !store->overflow && !store->badSender;
    }
    controlHandler->Release();
    propertyHandler->Release();
    selectionHandler->Release();
    structureHandler->Release();
}

void nativeNotificationClient(void* context) noexcept {
    auto& probe = *static_cast<NativeNotificationProbe*>(context);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        Hold<IUIAutomation> automation;
        if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, __uuidof(IUIAutomation),
                                    reinterpret_cast<void**>(automation.put()))) || !automation) {
            probe.unavailable = true;
        } else {
            runNativeNotificationSubscriber(*automation.ptr, probe);
        }
    }
    if (SUCCEEDED(com)) CoUninitialize();
    probe.done.store(true, std::memory_order_release);
}

} // namespace

KEEL_TEST(win32_accessibility_is_reachable_by_a_real_ui_automation_client) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true);
    KEEL_REQUIRE(rig.knob != nullptr);

    const Sentinel sentinel;
    ClientProbe probe;
    probe.hwnd = rig.hwnd();
    probe.sentinel = sentinel.hwnd();
    base::Thread client;
    KEEL_REQUIRE(client.start(rig.nrt, "keel-uia-client", &clientThreadEntry, &probe).ok());

    // The provider answers on this thread, so this thread must keep pumping while the client asks.
    // Bounded, because a test may not hang: a client that never finishes is a failure, not a wait.
    const double deadline = platform::now() + 20.0;
    while (!probe.done.load(std::memory_order_acquire) && platform::now() < deadline) {
        static_cast<void>(platform::pumpMessages(false));
        base::sleepMillis(rig.nrt, 1);
    }
    const bool finished = probe.done.load(std::memory_order_acquire);
    client.join(rig.nrt);
    KEEL_REQUIRE(finished);
    if (probe.unavailable.load(std::memory_order_acquire)) {
        KEEL_SKIP("UI Automation's client library is not available in this session");
    }
    if (!probe.sentinelSeen.load(std::memory_order_acquire)) {
        KEEL_SKIP("UI Automation answered a plain sentinel window through its default proxy, not its provider: it is "
                  "not answering in this session, so the path a screen reader takes cannot be checked now");
    }

    // Everything from here is the real path a screen reader takes: WM_GETOBJECT, the provider
    // marshalled across a thread boundary, the tree walked, a control named, and a parameter moved.
    KEEL_CHECK(probe.reached.load(std::memory_order_acquire));
    KEEL_CHECK(probe.descendants.load(std::memory_order_acquire) > 0);
    KEEL_CHECK(probe.sawKnob.load(std::memory_order_acquire));
    KEEL_CHECK_EQ(probe.controlType.load(std::memory_order_acquire), static_cast<long>(UIA_SliderControlTypeId));
    KEEL_CHECK(probe.moved.load(std::memory_order_acquire));
    KEEL_CHECK_NEAR(rig.knob->value, 0.75f, 1e-5f);
}

KEEL_TEST(win32_accessibility_real_client_retained_invoke_cannot_choose_replacement) {
    int selections = 0;
    int activations = 0;
    std::string activated;
    Rig rig(true);
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    ListView& choices = *rig.choices;
    choices.setOnSelect([&](std::optional<std::size_t>) { ++selections; });
    choices.setOnActivate([&](std::size_t row) {
        ++activations;
        activated = choices.rows()[row].text;
    });
    rig.window->renderFrame(true);
    const Sentinel sentinel;
    RetainedRowProbe rows;
    ClientProbe probe;
    probe.hwnd = rig.hwnd();
    probe.sentinel = sentinel.hwnd();
    probe.rows = &rows;
    base::Thread client;
    KEEL_REQUIRE(client.start(rig.nrt, "keel-uia-row-client", &clientThreadEntry, &probe).ok());

    bool replaced = false;
    bool staleHadNoEffect = false;
    const double deadline = platform::now() + 20.0;
    while (!probe.done.load(std::memory_order_acquire) && platform::now() < deadline) {
        static_cast<void>(platform::pumpMessages(false));
        const RowPhase phase = rows.phase.load(std::memory_order_acquire);
        if (phase == RowPhase::Held) {
            populateChoices(choices, kReplacementChoice);
            rig.window->renderFrame(true);
            replaced = choices.rowCount() == 2 && choices.rows()[1].text == kReplacementChoice;
            rows.phase.store(RowPhase::Replaced, std::memory_order_release);
        } else if (phase == RowPhase::StaleInvoked) {
            staleHadNoEffect = choices.selected() == std::optional<std::size_t>{0} &&
                               selections == 0 && activations == 0;
            rows.phase.store(RowPhase::EffectsObserved, std::memory_order_release);
        }
        base::sleepMillis(rig.nrt, 1);
    }
    if (!probe.done.load(std::memory_order_acquire)) {
        // Do not join an unanswered COM call or return while its client still borrows this rig.
        std::fputs("FAIL: retained UI Automation row client did not finish within 20 seconds\n", stderr);
        std::fflush(stderr);
        std::_Exit(EXIT_FAILURE);
    }
    client.join(rig.nrt);
    if (probe.unavailable.load(std::memory_order_acquire)) {
        KEEL_SKIP("UI Automation's client library is not available in this session");
    }
    if (!probe.sentinelSeen.load(std::memory_order_acquire)) {
        KEEL_SKIP("UI Automation did not return the independent sentinel's provider in this session");
    }
    KEEL_REQUIRE(replaced && rows.acquiredOriginal);
    KEEL_CHECK_EQ(rows.staleResult, static_cast<HRESULT>(UIA_E_ELEMENTNOTAVAILABLE));
    KEEL_CHECK(staleHadNoEffect);
    KEEL_REQUIRE(rows.acquiredReplacement);
    KEEL_REQUIRE(SUCCEEDED(rows.freshResult));
    KEEL_CHECK(choices.selected() == std::optional<std::size_t>{1});
    KEEL_CHECK_EQ(selections, 1);
    KEEL_CHECK_EQ(activations, 1);
    KEEL_CHECK(activated == kReplacementChoice);
}

KEEL_TEST(win32_accessibility_real_client_retained_dropdown_collapse) {
    CollapseRig fixture;
    Rig& rig = fixture.rig;
    Dropdown& choice = fixture.choice;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    const Sentinel sentinel;
    CollapseClientProbe collapse;
    ClientProbe probe;
    probe.hwnd = rig.hwnd();
    probe.sentinel = sentinel.hwnd();
    probe.collapse = &collapse;
    base::Thread client;
    KEEL_REQUIRE(client.start(rig.nrt, "keel-uia-collapse-client", &clientThreadEntry, &probe).ok());
    bool focusRestoredAtCollapse = false;
    bool unchangedAtCollapse = false;
    std::string focusAtCollapse;
    const double deadline = platform::now() + 20.0;
    while (!probe.done.load(std::memory_order_acquire) && platform::now() < deadline) {
        static_cast<void>(platform::pumpMessages(false));
        if (collapse.phase.load(std::memory_order_acquire) == CollapsePhase::Returned) {
            focusRestoredAtCollapse = rig.scene.focused() == &choice;
            unchangedAtCollapse = choice.selected() == 1 && choice.selectedText() == kCommittedChoice &&
                                  fixture.changes == 0 && rig.button->presses == 0;
            focusAtCollapse = rig.scene.focused() != nullptr ? rig.scene.focused()->typeName() : "none";
            collapse.phase.store(CollapsePhase::Observed, std::memory_order_release);
        }
        base::sleepMillis(rig.nrt, 1);
    }
    if (!probe.done.load(std::memory_order_acquire)) {
        std::fputs("FAIL: retained UI Automation Collapse client did not finish within 20 seconds\n", stderr);
        std::fflush(stderr);
        std::_Exit(EXIT_FAILURE);
    }
    client.join(rig.nrt);
    if (probe.unavailable.load(std::memory_order_acquire)) {
        KEEL_SKIP("UI Automation's client library is not available in this session");
    }
    if (!probe.sentinelSeen.load(std::memory_order_acquire)) {
        KEEL_SKIP("UI Automation did not return the independent sentinel's provider in this session");
    }
    const std::string_view finalFocus = rig.scene.focused() != nullptr ? rig.scene.focused()->typeName() : "none";
    std::printf("    Collapse observation: focus=%s restored=%d unchanged=%d; after background Invoke focus=%.*s\n",
                focusAtCollapse.c_str(), focusRestoredAtCollapse ? 1 : 0, unchangedAtCollapse ? 1 : 0,
                static_cast<int>(finalFocus.size()), finalFocus.data());
    KEEL_REQUIRE(collapse.acquired && collapse.initiallyClosed && collapse.opened);
    KEEL_CHECK(FAILED(collapse.unrelated));
    KEEL_CHECK(SUCCEEDED(collapse.collapse));
    KEEL_CHECK(collapse.closed && !choice.isOpen() && rig.scene.modalScope() == nullptr);
    KEEL_CHECK(collapse.valuePreserved && choice.selected() == 1 && choice.selectedText() == kCommittedChoice);
    KEEL_CHECK_EQ(fixture.changes, 0);
    KEEL_CHECK(focusRestoredAtCollapse);
    KEEL_CHECK(unchangedAtCollapse);
    KEEL_CHECK(collapse.backgroundReleased && rig.button->presses == 1);
}

// The fragment root's GetFocus is what a reader asks when it arrives, and when it doubts an event.
// A focus that rests on an item must be answered with the item: the element alone makes a reader
// announce the list and never the row (asked for by High Wired Nerves, whose rack modules focus their
// jacks and whose keyboard focuses its keys, as a menu focuses its rows).
KEEL_TEST(win32_accessibility_answers_a_focus_that_rests_on_an_item_with_the_item) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true);
    Hold<IRawElementProviderSimple> root(asSimple(rig.rootProvider()));
    KEEL_REQUIRE(root);
    Hold<IRawElementProviderFragmentRoot> fragmentRoot;
    KEEL_REQUIRE(SUCCEEDED(root->QueryInterface(__uuidof(IRawElementProviderFragmentRoot),
                                                reinterpret_cast<void**>(fragmentRoot.put()))));
    const auto focusName = [&]() {
        Hold<IRawElementProviderFragment> focus;
        if (FAILED(fragmentRoot->GetFocus(focus.put())) || !focus) {
            return std::string("(none)");
        }
        Hold<IRawElementProviderSimple> simple;
        if (FAILED(focus->QueryInterface(__uuidof(IRawElementProviderSimple), reinterpret_cast<void**>(simple.put())))) {
            return std::string("(not simple)");
        }
        return nameOf(*simple.ptr);
    };
    rig.scene.setFocus(rig.list);
    KEEL_CHECK_EQ(focusName(), std::string("Presets")); // the element itself, when no item holds the focus
    rig.list->focusedRow = 1;
    KEEL_CHECK_EQ(focusName(), std::string("Pad"));
    rig.list->focusedRow = 0;
    KEEL_CHECK_EQ(focusName(), std::string("Init"));
    rig.list->focusedRow = 7; // past the items: the element, not a provider for nothing
    KEEL_CHECK_EQ(focusName(), std::string("Presets"));
    rig.scene.setFocus(nullptr);
    KEEL_CHECK_EQ(focusName(), std::string("(none)"));
}

KEEL_TEST(win32_accessibility_consumes_the_scene_changes_it_reports) {
    Rig rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true);
    const std::shared_ptr<SemanticSurface>& surface = rig.scene.semanticSurface();

    // With the window's bridge listening, a change to the scene is queued rather than dropped: it
    // is the bridge's subscription that turns a knob moving into an event a screen reader hears.
    KEEL_REQUIRE(surface->listening());
    const std::uint64_t before = surface->version();
    rig.knob->value = 0.25f;
    rig.toggle->setEnabled(false); // a state change the scene itself reports
    KEEL_CHECK(surface->version() > before);

    // A frame is the delivery point, and the bridge drains what it is given, so nothing is left
    // sitting in the queue for the next one.
    static_cast<void>(rig.scene.frame(1.0));
    KEEL_CHECK_EQ(surface->queued(), std::size_t{0});

    // The whole point of draining on the UI thread: the queue does not grow without bound while a
    // control is being moved, which is what a meter or a dragged knob would otherwise do.
    for (int i = 0; i < 1000; ++i) {
        rig.toggle->checked = !rig.toggle->checked;
        rig.toggle->requestPaint();
    }
    static_cast<void>(rig.scene.frame(2.0));
    KEEL_CHECK_EQ(surface->queued(), std::size_t{0});
    KEEL_CHECK(surface->queued() < SemanticSurface::kMaxQueued);
}

KEEL_TEST(win32_accessibility_real_client_notifications_have_typed_identity_bound_payloads) {
    NotificationRig fixture;
    Rig& rig = fixture.rig;
    if (!rig.ready()) {
        KEEL_SKIP("no window (no renderer on this machine)");
    }
    rig.window->renderFrame(true);
    rig.scene.flushSemanticEvents();
    Sentinel sentinel;
    NativeNotificationProbe probe;
    probe.hwnd = rig.hwnd();
    probe.sentinel = sentinel.hwnd();
    base::Thread client;
    KEEL_REQUIRE(client.start(rig.nrt, "keel-uia-event-client", &nativeNotificationClient, &probe).ok());
    int performed = -1;
    bool rawControlRaised = false;
    const double deadline = platform::now() + 20.0;
    while (!probe.done.load(std::memory_order_acquire) && platform::now() < deadline) {
        static_cast<void>(platform::pumpMessages(false));
        const int requested = probe.request.load(std::memory_order_acquire);
        if (requested >= 0 && requested != performed) {
            switch (static_cast<NotificationPhase>(requested)) {
            case NotificationPhase::Sentinel:
                rawControlRaised = SUCCEEDED(sentinel.emitTestName());
                break;
            case NotificationPhase::FieldUnicode: fixture.field.setTestValue("Patch \xce\x94 \xce\xbb"); break;
            case NotificationPhase::FieldEmpty: fixture.field.setTestValue(""); break;
            case NotificationPhase::ComboUnicode:
                fixture.combo.setTestValue("Discarded intermediate");
                fixture.combo.setTestValue("Choice \xe9\x9b\xaa");
                break;
            case NotificationPhase::Range:
                fixture.range.value = 0.75f;
                fixture.range.notifyTestValue();
                break;
            case NotificationPhase::Toggle:
                fixture.toggle.checked = true;
                fixture.toggle.notifyTestState();
                break;
            case NotificationPhase::Expanded: fixture.combo.setTestExpanded(true); break;
            case NotificationPhase::Collapsed: fixture.combo.setTestExpanded(false); break;
            case NotificationPhase::OldRow:
                // No frame, event drain or client query may separate the old event from replacement.
                rig.choices->selectFromUser(1);
                rig.choices->setRows({{"Anchor choice", {}, false}, {kReplacementChoice, {}, false}});
                break;
            case NotificationPhase::FreshRow:
                rig.choices->setSelected(0);
                rig.choices->selectFromUser(1);
                break;
            case NotificationPhase::Count: break;
            }
            rig.scene.flushSemanticEvents();
            performed = requested;
            probe.completed.store(requested, std::memory_order_release);
        }
        base::sleepMillis(rig.nrt, 1);
    }
    if (!probe.done.load(std::memory_order_acquire)) {
        std::fputs("FAIL: native UI Automation notification subscriber did not finish within 20 seconds\n", stderr);
        std::fflush(stderr);
        std::_Exit(EXIT_FAILURE);
    }
    client.join(rig.nrt);
    if (probe.unavailable) KEEL_SKIP("UI Automation's client library is not available in this session");
    if (!probe.sentinelSeen) KEEL_SKIP("UI Automation returned the independent sentinel's default proxy in this session");
    KEEL_REQUIRE(probe.subscribed);
    KEEL_REQUIRE(rawControlRaised);
    // A readable name is not event delivery. This independent raw native callback must arrive first.
    KEEL_REQUIRE(probe.observed[static_cast<std::size_t>(NotificationPhase::Sentinel)]);
    const std::array<const char*, kNotificationPhases> labels{
        "independent-native-control", "string-unicode", "string-empty", "combo-string", "numeric-range",
        "toggle", "expanded", "collapsed", "queued-old-row", "fresh-row-selection"};
    for (int step = 0; step < kNotificationPhases; ++step) {
        const auto index = static_cast<std::size_t>(step);
        std::printf("    native event %s: matching-payload-and-runtime=%d callback-records=%zu\n",
                    labels[index], probe.observed[index] ? 1 : 0, probe.eventCounts[index]);
        KEEL_CHECK(probe.observed[index]);
    }
    KEEL_CHECK(probe.distinctRows);
    KEEL_CHECK(probe.oldRowQuiet);
    KEEL_CHECK(probe.wrongKindsAbsent);
    KEEL_CHECK(probe.comboCoalesced);
    KEEL_CHECK(probe.recorderClean);
    KEEL_CHECK(probe.unsubscribed);
}
