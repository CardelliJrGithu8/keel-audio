// Win32 window backend (docs/UI_DESIGN.md §10). One window class for every Keel window; the
// instance pointer lives in the window's user data. Frames are invalidation-driven: the scene
// asks for a frame, the window invalidates itself, WM_PAINT renders the scene's damage
// rectangle and presents it with vsync, and an animating scene asks for its next frame through a
// timer, which leaves the thread's queue empty between frames so that every timer on it - the
// window's tick, and a host's own - still fires (WM_PAINT says why). No quit message is ever
// posted (plugin hosts own the loop). The window keeps its scene's SystemPreferences current.

#include <keel/ui/platform/window.hpp>

#include "win32_accessibility.hpp"
#include "win32_support.hpp"

#include <keel/base/clock.hpp>
#include <keel/ui/core/theme.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <windows.h>
#include <windowsx.h>

namespace keel::ui::platform {

namespace {

constexpr UINT kBaseDpi = 96;
constexpr UINT_PTR kTickTimer = 1;
/// Paces an animating scene's frames. See WM_PAINT for why it is a timer and not a re-invalidation.
constexpr UINT_PTR kFrameTimer = 2;

/// The module this code was linked into: the plug-in bundle, or the executable of an application.
///
/// Keel links statically, so a host that has loaded several Keel plug-ins holds several independent
/// copies of this file, one per bundle. A window class belongs to the pair (name, hInstance), and a
/// window created from a class runs that class's window procedure - so every copy registering one
/// name against the *host executable's* instance would leave them sharing a single registration:
/// the first to register wins, the rest silently fail (RegisterClassEx returns 0 with
/// ERROR_CLASS_ALREADY_EXISTS), and their windows then run the first bundle's code. When the host
/// unloads that bundle - which it does routinely while scanning - every other Keel window in the
/// process is left calling into freed memory. Measured on 2026-09-17: two Keel bundles in one
/// process, the second's window procedure in the first's module, and a fatal callback exception
/// (0xC000041D) when the first was unloaded (docs/hosts/README.md).
HMODULE thisModule() noexcept {
    HMODULE module = nullptr;
    // The address of this function is in this module by construction, whichever module that is.
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&thisModule), &module);
    return module;
}

/// The class name this module registers, carrying its base address, so that no other module loaded
/// at the same time can share it. The name alone is not unique over time: Windows does not unregister
/// a DLL's window classes when it unloads it, and a module loaded afterwards can be given the freed base
/// address - measured on 2026-09-24 with ASLR test DLLs loaded one after another: a second DLL no larger
/// than the first got the first's base in every run, a larger one never did (the probe and its output are
/// in docs/reviews/2026-09-24-window-class/). That module finds the old class under its name, and unless
/// the two lay out their code alike, its window procedure points into the middle of the new module's
/// unrelated code, which every window made from that class runs (the probe's windows crashed on their
/// first message, with 0xC0000005 or 0xC000041D). So the name is not trusted: registerClass() compares
/// the class's procedure with this module's and replaces a class that runs anything else
/// (detail::registerWindowClass).
///
/// The prefix and the instance are read from outside since 2026-11-13: a product finds its own editor's
/// window among its host's by a class name that starts "KeelWindow." and a GCLP_HMODULE equal to its
/// module (A Moment In Time, for computer typing on the shared keyboard, for want of an accessor from an
/// editor to its window: docs/CAPABILITY_BACKLOG.md). A test holds both; change neither without telling it.
const std::wstring& className() {
    static const std::wstring name = [] {
        std::wstring text = L"KeelWindow.";
        auto value = reinterpret_cast<std::uintptr_t>(thisModule());
        for (int shift = static_cast<int>(sizeof(value)) * 8 - 4; shift >= 0; shift -= 4) {
            text.push_back(L"0123456789abcdef"[(value >> shift) & 0xf]);
        }
        return text;
    }();
    return name;
}

/// Posted to the window when a file dialog has been asked for, so that it opens on a later turn of
/// the message loop and never inside the scene routing that asked for it. Registered rather than
/// taken from the WM_APP range, because a plugin's window lives in a host's process and shares its
/// message numbers with it.
UINT fileDialogMessage() noexcept {
    static const UINT message = RegisterWindowMessageW(L"KeelFileDialogRequest");
    return message;
}

/// Posted when a drag of files out of the window has been asked for, for the same reason: the drag
/// runs its own modal loop, which must not start inside the scene routing that asked for it.
UINT fileDragMessage() noexcept {
    static const UINT message = RegisterWindowMessageW(L"KeelFileDragRequest");
    return message;
}

using detail::narrow;
using detail::widen;

base::Error windowError(const char* message) noexcept { return base::makeError(base::Domain::Ui, 3, message); }

Key mapKey(WPARAM vk, LPARAM lParam) noexcept {
    if (vk >= 'A' && vk <= 'Z') {
        return static_cast<Key>(static_cast<int>(Key::A) + static_cast<int>(vk - 'A'));
    }
    if (vk >= '0' && vk <= '9') {
        return static_cast<Key>(static_cast<int>(Key::Digit0) + static_cast<int>(vk - '0'));
    }
    if (vk >= VK_F1 && vk <= VK_F12) {
        return static_cast<Key>(static_cast<int>(Key::F1) + static_cast<int>(vk - VK_F1));
    }
    const bool extended = (lParam & (1 << 24)) != 0;
    switch (vk) {
    case VK_RETURN:
        return extended ? Key::NumpadEnter : Key::Enter;
    case VK_ESCAPE:
        return Key::Escape;
    case VK_TAB:
        return Key::Tab;
    case VK_BACK:
        return Key::Backspace;
    case VK_DELETE:
        return Key::Delete;
    case VK_INSERT:
        return Key::Insert;
    case VK_SPACE:
        return Key::Space;
    case VK_LEFT:
        return Key::Left;
    case VK_RIGHT:
        return Key::Right;
    case VK_UP:
        return Key::Up;
    case VK_DOWN:
        return Key::Down;
    case VK_HOME:
        return Key::Home;
    case VK_END:
        return Key::End;
    case VK_PRIOR:
        return Key::PageUp;
    case VK_NEXT:
        return Key::PageDown;
    case VK_SHIFT:
    case VK_LSHIFT:
    case VK_RSHIFT:
        return Key::Shift;
    case VK_CONTROL:
    case VK_LCONTROL:
    case VK_RCONTROL:
        return Key::Control;
    case VK_MENU:
    case VK_LMENU:
    case VK_RMENU:
        return Key::Alt;
    case VK_LWIN:
    case VK_RWIN:
        return Key::Command;
    case VK_OEM_MINUS:
        return Key::Minus;
    case VK_OEM_PLUS:
        return Key::Equal;
    case VK_OEM_COMMA:
        return Key::Comma;
    case VK_OEM_PERIOD:
        return Key::Period;
    case VK_OEM_2:
        return Key::Slash;
    case VK_OEM_5:
        return Key::Backslash;
    case VK_OEM_1:
        return Key::Semicolon;
    case VK_OEM_7:
        return Key::Quote;
    case VK_OEM_4:
        return Key::BracketLeft;
    case VK_OEM_6:
        return Key::BracketRight;
    case VK_OEM_3:
        return Key::Grave;
    case VK_ADD:
        return Key::NumpadAdd;
    case VK_SUBTRACT:
        return Key::NumpadSubtract;
    case VK_MULTIPLY:
        return Key::NumpadMultiply;
    case VK_DIVIDE:
        return Key::NumpadDivide;
    case VK_DECIMAL:
        return Key::NumpadDecimal;
    default:
        return Key::Unknown;
    }
}

Modifiers currentModifiers() noexcept {
    Modifiers m;
    m.shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    m.control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    m.alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
    m.command = m.control;
    return m;
}

std::uint32_t buttonsFrom(WPARAM keys) noexcept {
    std::uint32_t mask = 0;
    if (keys & MK_LBUTTON) {
        mask |= PointerEvent::mask(PointerButton::Primary);
    }
    if (keys & MK_RBUTTON) {
        mask |= PointerEvent::mask(PointerButton::Secondary);
    }
    if (keys & MK_MBUTTON) {
        mask |= PointerEvent::mask(PointerButton::Middle);
    }
    if (keys & MK_XBUTTON1) {
        mask |= PointerEvent::mask(PointerButton::Back);
    }
    if (keys & MK_XBUTTON2) {
        mask |= PointerEvent::mask(PointerButton::Forward);
    }
    return mask;
}

/// The system cursor resource id for a Cursor (the OCR_/IDC_ numbers of the Windows SDK).
WORD cursorResource(Cursor cursor) noexcept {
    switch (cursor) {
    case Cursor::Hand:
        return 32649;
    case Cursor::IBeam:
        return 32513;
    case Cursor::Crosshair:
        return 32515;
    case Cursor::ResizeHorizontal:
        return 32644;
    case Cursor::ResizeVertical:
        return 32645;
    case Cursor::ResizeDiagonalUp:
        return 32643;
    case Cursor::ResizeDiagonalDown:
        return 32642;
    case Cursor::Move:
        return 32646;
    case Cursor::NotAllowed:
        return 32648;
    case Cursor::Arrow:
    case Cursor::Hidden:
        return 32512;
    }
    return 32512;
}

/// Encodes one code point as UTF-8 into `out` (terminated); returns the byte count.
std::size_t encodeUtf8(std::uint32_t cp, char* out) noexcept {
    if (cp < 0x80) {
        out[0] = static_cast<char>(cp);
        out[1] = 0;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = static_cast<char>(0xc0 | (cp >> 6));
        out[1] = static_cast<char>(0x80 | (cp & 0x3f));
        out[2] = 0;
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = static_cast<char>(0xe0 | (cp >> 12));
        out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out[2] = static_cast<char>(0x80 | (cp & 0x3f));
        out[3] = 0;
        return 3;
    }
    out[0] = static_cast<char>(0xf0 | (cp >> 18));
    out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
    out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    out[3] = static_cast<char>(0x80 | (cp & 0x3f));
    out[4] = 0;
    return 4;
}

class Win32Window final : public Window, private detail::DropSink {
public:
    Win32Window(Scene& scene, gpu::Renderer& renderer, bool vsync) : scene_(&scene), renderer_(&renderer), vsync_(vsync) {}

    ~Win32Window() override {
        // Whoever is still inside runPendingDialogs on this stack learns that the window has gone.
        *alive_ = false;
        // The window procedure is unhooked before DestroyWindow, so WM_DESTROY never reaches
        // handle(): everything it would have released is released here instead.
        teardown();
        if (hwnd_ != nullptr) {
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            DestroyWindow(hwnd_);
            hwnd_ = nullptr;
        }
    }

    base::Status init(const WindowOptions& options) {
        hostKeyboard_ = options.hostKeyboard;
        if (const base::Status registered = registerClass(); !registered.ok()) {
            return registered;
        }
        const bool child = options.parent != nullptr;
        DWORD style = 0;
        DWORD exStyle = 0;
        if (child) {
            style = WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN;
        } else if (!options.decorated) {
            style = WS_POPUP | WS_CLIPCHILDREN;
        } else {
            style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
            if (!options.resizable) {
                style &= ~static_cast<DWORD>(WS_THICKFRAME | WS_MAXIMIZEBOX);
            } else if (options.aspectRatio > 0.0f || !options.contentSize.isEmpty()) {
                // Maximized, the window would take the desk's proportions rather than its own.
                style &= ~static_cast<DWORD>(WS_MAXIMIZEBOX);
            }
        }
        // The creating thread stays in the window's DPI awareness context from here on, so every
        // later call (client rectangles, positioning, message coordinates) speaks physical pixels
        // consistently: per-monitor v2 for windows we own, the parent's context for an embedded
        // child (a host's UI thread already runs in it, so this is a no-op there).
        if (child) {
            SetThreadDpiAwarenessContext(GetWindowDpiAwarenessContext(static_cast<HWND>(options.parent)));
        } else {
            SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        }
        const UINT dpi = child ? GetDpiForWindow(static_cast<HWND>(options.parent)) : GetDpiForSystem();
        dpiScale_ = static_cast<float>(dpi == 0 ? kBaseDpi : dpi) / static_cast<float>(kBaseDpi);
        minimum_ = options.minimumSize;
        maximum_ = options.maximumSize;
        aspect_ = options.aspectRatio;
        content_ = options.contentSize;
        menuAllowed_ = !child && options.decorated; // only a title bar opens the window's menu
        RECT rect{0, 0, static_cast<LONG>(std::lround(options.size.width * dpiScale_)),
                  static_cast<LONG>(std::lround(options.size.height * dpiScale_))};
        if (!child) {
            AdjustWindowRectExForDpi(&rect, style, FALSE, exStyle, dpi);
        }
        const std::wstring title = widen(options.title);
        hwnd_ = CreateWindowExW(exStyle, className().c_str(), title.c_str(), style, child ? 0 : CW_USEDEFAULT,
                                child ? 0 : CW_USEDEFAULT, rect.right - rect.left, rect.bottom - rect.top,
                                static_cast<HWND>(options.parent), nullptr, thisModule(), this);
        if (hwnd_ == nullptr) {
            return windowError("CreateWindowEx failed");
        }
        // The monitor the window landed on may differ from the system DPI.
        const UINT actual = GetDpiForWindow(hwnd_);
        if (actual != 0 && actual != dpi && !child) {
            dpiScale_ = static_cast<float>(actual) / static_cast<float>(kBaseDpi);
            applyClientSize(options.size);
        }
        RECT client{};
        GetClientRect(hwnd_, &client);
        pixelWidth_ = static_cast<std::uint32_t>(std::max<LONG>(client.right - client.left, 1));
        pixelHeight_ = static_cast<std::uint32_t>(std::max<LONG>(client.bottom - client.top, 1));
        auto target = renderer_->createWindowTarget(hwnd_, pixelWidth_, pixelHeight_);
        KEEL_TRY(target);
        target_ = std::move(target.value());
        // Support switches: KEEL_UI_FRAMES=full renders and presents whole frames only;
        // KEEL_UI_STATS=1 prints one line per frame to stderr.
        if (const char* frames = std::getenv("KEEL_UI_FRAMES"); frames != nullptr && std::strcmp(frames, "full") == 0) {
            fullFramesOnly_ = true;
        }
        printStats_ = std::getenv("KEEL_UI_STATS") != nullptr;
        // The apartment both services need. A thread another library has already committed to a
        // multi-threaded apartment keeps it, and then this window has neither dialogs nor drops:
        // the shell's dialog is apartment-threaded, and the drag registration refuses outright.
        // An application that wants them calls prepareThread() before it starts anything else.
        const HRESULT ole = OleInitialize(nullptr);
        oleOwned_ = SUCCEEDED(ole);
        comReady_ = oleOwned_;
        open_ = true;
        if (options.acceptFileDrops) {
            dropTarget_ = detail::registerFileDrops(hwnd_, *this);
        }
        // The window answers UI Automation from here on: a screen reader asking WM_GETOBJECT gets
        // a provider over the scene's semantic surface (docs/adr/0023-accessibility-model.md).
        accessibility_ = detail::createAccessibility(hwnd_, *scene_);
        scene_->setHost(this);
        followSystem();
        updateZoom();
        scene_->setSize(sceneSize());
        if (options.tickIntervalMs > 0) {
            SetTimer(hwnd_, kTickTimer, std::max<UINT>(options.tickIntervalMs, USER_TIMER_MINIMUM), nullptr);
        }
        if (options.visible) {
            ShowWindow(hwnd_, SW_SHOW);
        }
        return {};
    }

    // ---- Window ------------------------------------------------------------------------------
    void* nativeHandle() const noexcept override { return hwnd_; }
    Scene& scene() const noexcept override { return *scene_; }
    Size size() const noexcept override {
        return {static_cast<float>(pixelWidth_) / dpiScale_, static_cast<float>(pixelHeight_) / dpiScale_};
    }
    float scale() const noexcept override { return dpiScale_ * zoom_; }
    float dpiScale() const noexcept override { return dpiScale_; }
    float zoom() const noexcept override { return zoom_; }
    std::uint32_t pixelWidth() const noexcept override { return pixelWidth_; }
    std::uint32_t pixelHeight() const noexcept override { return pixelHeight_; }
    void setSize(Size size) override { applyClientSize(size); }
    void setPixelSize(std::uint32_t width, std::uint32_t height) override { applyPixelSize(width, height); }
    void setContentSize(Size size) override {
        content_ = size;
        rescale(true);
    }
    void setSizeLimits(Size minimum, Size maximum, float aspectRatio) override {
        minimum_ = minimum;
        maximum_ = maximum;
        aspect_ = aspectRatio;
    }
    void setTitle(const char* title) override {
        if (hwnd_ != nullptr) {
            SetWindowTextW(hwnd_, widen(title).c_str());
        }
    }
    bool addMenuCommand(std::uint32_t command, const char* text) override {
        if (hwnd_ == nullptr || !menuAllowed_ || command >= kMaxMenuCommands || text == nullptr) {
            return false;
        }
        HMENU menu = GetSystemMenu(hwnd_, FALSE);
        if (menu == nullptr) {
            return false;
        }
        if (!menuSeparated_) {
            menuSeparated_ = AppendMenuW(menu, MF_SEPARATOR, 0, nullptr) != FALSE;
        }
        return AppendMenuW(menu, MF_STRING, menuId(command), widen(text).c_str()) != FALSE;
    }
    void setMenuCommandChecked(std::uint32_t command, bool checked) override {
        if (hwnd_ == nullptr || !menuAllowed_ || command >= kMaxMenuCommands) {
            return;
        }
        if (HMENU menu = GetSystemMenu(hwnd_, FALSE); menu != nullptr) {
            CheckMenuItem(menu, menuId(command), MF_BYCOMMAND | (checked ? MF_CHECKED : MF_UNCHECKED));
        }
    }
    void show() override {
        if (hwnd_ != nullptr) {
            ShowWindow(hwnd_, SW_SHOW);
        }
    }
    void hide() override {
        if (hwnd_ != nullptr) {
            ShowWindow(hwnd_, SW_HIDE);
        }
    }
    void close() override {
        if (hwnd_ != nullptr) {
            DestroyWindow(hwnd_);
        }
    }
    bool isOpen() const noexcept override { return open_; }
    gpu::RenderTarget* renderTarget() const noexcept override { return target_.get(); }
    void setListener(WindowListener* listener) noexcept override { listener_ = listener; }
    bool acceptsFileDrops() const noexcept override { return dropTarget_ != nullptr; }

    bool renderFrame(bool force) override {
        if (!open_ || target_ == nullptr) {
            return false;
        }
        const double t = now();
        scene_->frame(t);
        if (renderFailing_ && t < renderRetryAt_) {
            return false; // the last frame failed: what it would have drawn is still owed, and is tried again shortly
        }
        if (!force && !renderFailing_ && !scene_->needsPaint()) {
            return false;
        }
        const Rect damage = scene_->paint(list_);
        gpu::RenderParams params;
        params.scale = scale();
        params.clearColor = scene_->theme().color(theme::kColorBackground, Color::black());
        if (!force && !fullFramesOnly_ && !renderFailing_) {
            params.region = damage; // the renderer draws and presents only what changed
        }
        // Drawn and shown, or neither. A frame that was drawn and could not be shown is a failed frame:
        // counting it as one that happened left the window on its last picture with the scene believing
        // itself painted.
        base::Status presented = renderer_->render(list_, *target_, params);
        if (presented.ok()) {
            presented = renderer_->present(*target_, vsync_);
        }
        if (!presented.ok()) {
            frameFailed(presented.error(), t);
            return false;
        }
        if (renderFailing_) {
            renderFailing_ = false;
            if (listener_ != nullptr) {
                listener_->onRenderRestored(*this);
            }
        }
        stats_ = renderer_->lastFrameStats();
        ++frames_;
        if (printStats_) {
            std::fprintf(stderr, "frame %llu region %d,%d %dx%d partial %d instances %u raster %u resets %u bytes %llu present %s\n",
                         static_cast<unsigned long long>(frames_), stats_.region.x, stats_.region.y, stats_.region.width,
                         stats_.region.height, stats_.partial ? 1 : 0, stats_.instances, stats_.rasterizations, stats_.atlasResets,
                         static_cast<unsigned long long>(stats_.coverageBytesUploaded), presented.ok() ? "ok" : "failed");
        }
        return true;
    }
    std::uint64_t frameCount() const noexcept override { return frames_; }
    std::uint64_t failedFrameCount() const noexcept override { return failedFrames_; }
    const gpu::FrameStats& lastFrameStats() const noexcept override { return stats_; }

    // ---- SceneHost ---------------------------------------------------------------------------
    void requestFrame() override {
        // Not from inside WM_PAINT: an animating element's tick runs in the frame and asks for the
        // next one, and invalidating there leaves a paint pending for as long as it animates - the
        // same starvation of every timer on the thread that WM_PAINT's comment describes, by the
        // scene's route rather than the window's. WM_PAINT decides whether there is more to draw
        // after the frame, and asks through the frame timer.
        if (hwnd_ != nullptr && open_ && !painting_) {
            InvalidateRect(hwnd_, nullptr, FALSE);
        }
    }
    void cursorChanged(Cursor cursor) override {
        if (hwnd_ == nullptr || !pointerInside_) {
            return;
        }
        applyCursor(cursor);
    }
    bool writeClipboardText(std::string_view text) override {
        if (hwnd_ == nullptr || !OpenClipboard(hwnd_)) {
            return false;
        }
        bool ok = false;
        if (EmptyClipboard()) {
            const std::wstring wide = widen(std::string(text).c_str());
            const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
            if (HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                if (void* memory = GlobalLock(handle)) {
                    std::memcpy(memory, wide.c_str(), bytes);
                    GlobalUnlock(handle);
                    ok = SetClipboardData(CF_UNICODETEXT, handle) != nullptr;
                }
                if (!ok) {
                    GlobalFree(handle);
                }
            }
        }
        CloseClipboard();
        return ok;
    }
    bool readClipboardText(std::string& out) override {
        if (hwnd_ == nullptr || !OpenClipboard(hwnd_)) {
            return false;
        }
        out.clear();
        if (HANDLE handle = GetClipboardData(CF_UNICODETEXT)) {
            if (const void* memory = GlobalLock(handle)) {
                out = narrow(static_cast<const wchar_t*>(memory));
                GlobalUnlock(handle);
            }
        }
        CloseClipboard();
        return true; // a clipboard without text reads as empty
    }
    bool supportsFileDialogs() const override { return comReady_ && hwnd_ != nullptr; }
    bool requestFileDialog(const FileDialogRequest& request, FileDialogCallback done) override {
        if (!supportsFileDialogs() || !done) {
            return false;
        }
        // The dialog runs its own modal loop, so it must not start inside the scene routing that
        // asked for it: the request waits for a turn of the message loop of its own.
        pendingDialogs_.emplace_back(request, std::move(done));
        PostMessageW(hwnd_, fileDialogMessage(), 0, 0);
        return true;
    }
    bool supportsFileDrags() const override { return comReady_ && hwnd_ != nullptr; }
    bool requestFileDrag(std::vector<std::string> paths, FileDragCallback done) override {
        if (!supportsFileDrags() || paths.empty() || dragPending_ || dragRunning_) {
            return false;
        }
        for (const std::string& path : paths) {
            if (GetFileAttributesW(widen(path).c_str()) == INVALID_FILE_ATTRIBUTES) {
                return false; // nothing there to hand over, and a target would say so far less clearly
            }
        }
        dragPaths_ = std::move(paths);
        dragDone_ = std::move(done);
        dragPending_ = true;
        PostMessageW(hwnd_, fileDragMessage(), 0, 0);
        return true;
    }

private:
    // ---- DropSink ----------------------------------------------------------------------------
    bool fileDrag(DropKind kind, POINT screen, const std::vector<std::string>& paths) override {
        if (!open_) {
            return false;
        }
        DropEvent event;
        event.kind = kind;
        event.paths = paths;
        event.modifiers = currentModifiers();
        event.time = now();
        if (kind != DropKind::Leave) {
            POINT client = screen;
            ScreenToClient(hwnd_, &client);
            const float s = scale();
            event.scenePosition = {static_cast<float>(client.x) / s, static_cast<float>(client.y) / s};
        } else {
            event.scenePosition = {-1.0f, -1.0f};
        }
        const bool taken = scene_->drop(event);
        // A drag paints (the target lights up) while no input message is arriving, so ask for the
        // frame the drop loop would otherwise not produce.
        if (scene_->needsPaint()) {
            requestFrame();
        }
        return taken;
    }

    /// Runs the dialogs that were asked for, one after another. Each Show pumps its own loop, so
    /// another request can arrive mid-dialog; it waits its turn here rather than nesting. That
    /// loop also dispatches to this window, and a host may close the editor from it, so the
    /// window's own life is checked before anything of it is touched again.
    void runPendingDialogs() {
        if (dialogRunning_) {
            return;
        }
        dialogRunning_ = true;
        const std::shared_ptr<bool> alive = alive_; // outlives the window
        while (!pendingDialogs_.empty() && open_) {
            auto pending = std::move(pendingDialogs_.front());
            pendingDialogs_.erase(pendingDialogs_.begin());
            // A plugin's editor is a child window; the dialog must be owned by the top-level one,
            // or the host's window stays live behind it and the dialog can fall behind it too.
            const HWND owner = GetAncestor(hwnd_, GA_ROOT);
            FileDialogResult result;
            static_cast<void>(detail::runFileDialog(owner, pending.first, result));
            if (!*alive || !open_) {
                return; // the window went away while the dialog was up: nobody to report to
            }
            pending.second(result); // cancelling gives no paths, which is not a failure
            if (!*alive) {
                return;
            }
        }
        dialogRunning_ = false;
    }

    /// Starts the drag that was asked for, if the press that asked for it is still going on. A
    /// posted message is handed out before input, so a quick flick can have let go already with its
    /// release still queued behind this; a drag started then would drop at once wherever the
    /// pointer was, most likely back on this window. So the press counts as over when its release
    /// is waiting in the queue, whatever the button reads now - a person who let go and pressed
    /// again elsewhere must not find that second press dragging the first one's files - and
    /// otherwise when the button is not physically held. Either way the element's press is over
    /// before `done` runs: a drag that starts takes the pointer, which reaches this window as
    /// WM_CAPTURECHANGED and cancels it, and one that does not start cancels it here, so the
    /// queued release finds nothing pressed to click. The drag's loop dispatches to this window
    /// too, and a host may close the editor from it.
    void runPendingDrag() {
        if (!dragPending_ || dragRunning_) {
            return;
        }
        dragPending_ = false;
        const std::vector<std::string> paths = std::move(dragPaths_);
        const FileDragCallback done = std::move(dragDone_);
        dragPaths_.clear();
        dragDone_ = nullptr;
        MSG queued{};
        // WM_LBUTTONUP is the primary button's release even with the buttons swapped.
        const bool releaseQueued = PeekMessageW(&queued, hwnd_, WM_LBUTTONUP, WM_LBUTTONUP, PM_NOREMOVE) != FALSE;
        bool dropped = false;
        if (!releaseQueued && detail::primaryButtonHeld()) {
            dragRunning_ = true;
            const std::shared_ptr<bool> alive = alive_; // outlives the window
            dropped = detail::startFileDrag(paths);
            if (!*alive) {
                return; // the window went away inside the drag: nobody to report to
            }
            dragRunning_ = false;
            if (!open_) {
                return;
            }
            // The drag's loop kept the button's release to itself: nothing may stay pressed, and the
            // window holds no capture a release will never come to give back.
            buttonsHeld_ = 0;
            if (GetCapture() == hwnd_) {
                ReleaseCapture();
            }
            scene_->cancelPointer();
        } else {
            // No drag, but the press is over all the same. buttonsHeld_ stays: the queued release
            // (or the one still to come) clears it and gives the window's capture back.
            scene_->cancelPointer();
        }
        if (done) {
            done(dropped ? FileDragOutcome::Dropped : FileDragOutcome::Cancelled);
        }
    }

    /// Releases what the window took from the platform. Runs once, from WM_DESTROY or from the
    /// destructor, whichever comes first.
    void teardown() {
        if (!tornDown_) {
            tornDown_ = true;
            open_ = false;
            // A request whose dialog never opened is dropped without a callback: its owner is
            // going away with the window. So is a drag that never started.
            pendingDialogs_.clear();
            dragPending_ = false;
            dragPaths_.clear();
            dragDone_ = nullptr;
            if (hwnd_ != nullptr) {
                KillTimer(hwnd_, kTickTimer);
                KillTimer(hwnd_, kFrameTimer);
                frameTimer_ = false;
            }
            detail::revokeFileDrops(hwnd_, dropTarget_);
            dropTarget_ = nullptr;
            // Before the scene's host is cleared: the bridge drops its observer on the way out, and
            // a screen reader still holding a provider is answered "gone" rather than crashed.
            detail::destroyAccessibility(accessibility_);
            accessibility_ = nullptr;
            target_.reset();
            scene_->setHost(nullptr);
            if (oleOwned_) {
                OleUninitialize();
                oleOwned_ = false;
            }
            comReady_ = false;
        }
    }

    /// Registers this module's window class, once per loaded module. Both the class and the windows
    /// made from it are this module's, never the host executable's: see thisModule() for what sharing
    /// one costs. A class of this name that already exists before the first registration can only
    /// be one an unloaded module left at the same base address (className()); a class cannot go
    /// stale while its own module is loaded, so the check runs once, and the static serialises it
    /// against two host threads opening editors at the same moment.
    static base::Status registerClass() {
        static const base::Status once = []() -> base::Status {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_DBLCLKS | CS_OWNDC;
            wc.lpfnWndProc = &Win32Window::windowProc;
            wc.hInstance = thisModule();
            wc.hCursor = nullptr; // set per WM_SETCURSOR from the scene
            wc.hbrBackground = nullptr;
            wc.lpszClassName = className().c_str();
            return detail::registerWindowClass(wc);
        }();
        return once;
    }

    [[nodiscard]] UINT currentDpi() const noexcept { return static_cast<UINT>(std::lround(dpiScale_ * kBaseDpi)); }

    void applyClientSize(Size size) {
        applyPixelSize(static_cast<std::uint32_t>(std::max(1L, std::lround(size.width * dpiScale_))),
                       static_cast<std::uint32_t>(std::max(1L, std::lround(size.height * dpiScale_))));
    }

    void applyPixelSize(std::uint32_t width, std::uint32_t height) {
        if (hwnd_ == nullptr) {
            return;
        }
        RECT rect{0, 0, static_cast<LONG>(std::max(width, 1u)), static_cast<LONG>(std::max(height, 1u))};
        const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
        const DWORD exStyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_EXSTYLE));
        if ((style & WS_CHILD) == 0) {
            AdjustWindowRectExForDpi(&rect, style, FALSE, exStyle, currentDpi());
        }
        SetWindowPos(hwnd_, nullptr, 0, 0, rect.right - rect.left, rect.bottom - rect.top,
                     SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    /// The scene's size: the content size when the window zooms, the client size otherwise.
    [[nodiscard]] Size sceneSize() const noexcept { return content_.isEmpty() ? size() : content_; }

    /// Puts what the person asks of every application on the scene, which tells its observers only
    /// of a change (docs/VISUAL_SYSTEM.md §15).
    void followSystem() { scene_->setSystemPreferences(platform::systemPreferences()); }

    /// The content zoom that fills the client area, by the smaller of the two axis ratios.
    void updateZoom() noexcept {
        zoom_ = 1.0f;
        if (!content_.isEmpty()) {
            const float byWidth = static_cast<float>(pixelWidth_) / (content_.width * dpiScale_);
            const float byHeight = static_cast<float>(pixelHeight_) / (content_.height * dpiScale_);
            zoom_ = std::max(std::min(byWidth, byHeight), 1.0e-3f);
        }
        detail::setAccessibilityScale(accessibility_, scale());
    }

    /// After the monitor scale, the zoom or the client area changed: the scene takes its size again
    /// and, when `whole`, paints everywhere, because every device pixel may now show another part
    /// of it - a zoom changes nothing the scene would call damage.
    void rescale(bool whole) {
        updateZoom();
        scene_->setSize(sceneSize());
        if (whole) {
            scene_->root().requestPaint();
        }
        requestFrame();
    }

    /// Holds a top-level window's client area to the aspect ratio while the person drags: a side
    /// edge sets the width, the top or bottom edge the height, a corner the width; within the limits.
    void holdAspect(UINT edge, RECT& rect) const noexcept {
        RECT frame{0, 0, 0, 0};
        const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
        AdjustWindowRectExForDpi(&frame, style, FALSE, 0, currentDpi());
        const LONG frameWidth = frame.right - frame.left;
        const LONG frameHeight = frame.bottom - frame.top;
        double width = static_cast<double>(std::max<LONG>(rect.right - rect.left - frameWidth, 1));
        const double height = static_cast<double>(std::max<LONG>(rect.bottom - rect.top - frameHeight, 1));
        if (edge == WMSZ_TOP || edge == WMSZ_BOTTOM) {
            width = height * aspect_;
        }
        double lowest = std::max(static_cast<double>(minimum_.width) * dpiScale_, static_cast<double>(minimum_.height) * dpiScale_ * aspect_);
        double highest = 1.0e9;
        if (maximum_.width > 0.0f) {
            highest = std::min(highest, static_cast<double>(maximum_.width) * dpiScale_);
        }
        if (maximum_.height > 0.0f) {
            highest = std::min(highest, static_cast<double>(maximum_.height) * dpiScale_ * aspect_);
        }
        lowest = std::max(lowest, 1.0);
        highest = std::max(highest, lowest);
        const LONG clientWidth = static_cast<LONG>(std::lround(std::clamp(width, lowest, highest)));
        const LONG clientHeight = std::max<LONG>(static_cast<LONG>(std::lround(static_cast<double>(clientWidth) / aspect_)), 1);
        const LONG outerWidth = clientWidth + frameWidth;
        const LONG outerHeight = clientHeight + frameHeight;
        if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT) {
            rect.left = rect.right - outerWidth;
        } else {
            rect.right = rect.left + outerWidth;
        }
        if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT) {
            rect.top = rect.bottom - outerHeight;
        } else {
            rect.bottom = rect.top + outerHeight;
        }
    }

    void applyCursor(Cursor cursor) {
        if (cursor == Cursor::Hidden) {
            SetCursor(nullptr);
            return;
        }
        SetCursor(LoadCursorW(nullptr, MAKEINTRESOURCEW(cursorResource(cursor))));
    }

    PointerEvent pointerAt(LPARAM lParam, WPARAM keys) const noexcept {
        PointerEvent e;
        const float s = scale();
        e.scenePosition = {static_cast<float>(GET_X_LPARAM(lParam)) / s, static_cast<float>(GET_Y_LPARAM(lParam)) / s};
        e.buttonsDown = buttonsFrom(keys);
        e.modifiers = currentModifiers();
        e.time = now();
        return e;
    }

    void resized(std::uint32_t width, std::uint32_t height) {
        width = std::max(width, 1u);
        height = std::max(height, 1u);
        if (width == pixelWidth_ && height == pixelHeight_) {
            return;
        }
        pixelWidth_ = width;
        pixelHeight_ = height;
        if (target_ != nullptr) {
            // A target that could not be resized is one the renderer makes again at its next frame; the
            // failure is a failed frame like any other, and was discarded until 2026-11-12.
            if (const base::Status sized = renderer_->resizeTarget(*target_, width, height); !sized.ok()) {
                frameFailed(sized.error(), now());
            }
        }
        // Whole: the swap chain's new buffers hold nothing yet, even where the scene did not change.
        rescale(true);
        if (listener_ != nullptr) {
            listener_->onResized(*this, size());
        }
    }

    /// A frame that could not be drawn or shown. Painting the scene spent its damage, so the whole
    /// scene is owed again; the listener hears of the first failure of a run; and the next attempt
    /// waits, because a window that fails every frame would otherwise build a display list sixty
    /// times a second for nothing.
    void frameFailed(const base::Error& error, double at) {
        ++failedFrames_;
        renderRetryAt_ = at + kRenderRetrySeconds;
        scene_->root().requestPaint();
        if (!renderFailing_) {
            renderFailing_ = true;
            if (printStats_) {
                std::fprintf(stderr, "frame failed: %s\n", error.message);
            }
            if (listener_ != nullptr) {
                listener_->onRenderFailed(*this, error);
            }
        }
    }

    void button(PointerKind kind, PointerButton button, LPARAM lParam, WPARAM keys, std::uint32_t clicks) {
        PointerEvent e = pointerAt(lParam, keys);
        e.kind = kind;
        e.button = button;
        e.clickCount = clicks;
        if (kind == PointerKind::Down) {
            if (buttonsHeld_ == 0) {
                SetCapture(hwnd_);
            }
            buttonsHeld_ |= PointerEvent::mask(button);
            if (!hostKeyboard_ && (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_CHILD) != 0) {
                SetFocus(hwnd_); // embedded editors take keyboard focus on click
            }
        } else {
            buttonsHeld_ &= ~PointerEvent::mask(button);
        }
        scene_->pointer(e);
        if (kind == PointerKind::Up && buttonsHeld_ == 0 && GetCapture() == hwnd_) {
            ReleaseCapture();
        }
    }

    LRESULT handle(UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == fileDialogMessage()) {
            runPendingDialogs();
            return 0;
        }
        if (message == fileDragMessage()) {
            runPendingDrag();
            return 0;
        }
        switch (message) {
        case WM_SIZE:
            if (wParam == SIZE_MINIMIZED) {
                // A minimized window has no client area, and that is not a size anyone chose. Taken as
                // one it was a resize to one pixel: the swap chain made one pixel wide, the scene laid
                // out in it, and the listener told - and the standalone's listener records what it is
                // told as the editor's size, so a session saved while minimized reopened at the
                // smallest size its policy allows (found by reading, 2026-11-11). Restoring sends the
                // size the window had, which resized() then finds unchanged.
                return 0;
            }
            resized(static_cast<std::uint32_t>(LOWORD(lParam)), static_cast<std::uint32_t>(HIWORD(lParam)));
            return 0;
        case WM_GETMINMAXINFO: {
            auto* info = reinterpret_cast<MINMAXINFO*>(lParam);
            const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
            if ((style & WS_CHILD) == 0) {
                RECT rect{0, 0, static_cast<LONG>(std::lround(minimum_.width * dpiScale_)), static_cast<LONG>(std::lround(minimum_.height * dpiScale_))};
                AdjustWindowRectExForDpi(&rect, style, FALSE, 0, currentDpi());
                info->ptMinTrackSize.x = rect.right - rect.left;
                info->ptMinTrackSize.y = rect.bottom - rect.top;
                if (maximum_.width > 0.0f || maximum_.height > 0.0f) {
                    RECT most{0, 0, static_cast<LONG>(std::lround(maximum_.width * dpiScale_)), static_cast<LONG>(std::lround(maximum_.height * dpiScale_))};
                    AdjustWindowRectExForDpi(&most, style, FALSE, 0, currentDpi());
                    if (maximum_.width > 0.0f) {
                        info->ptMaxTrackSize.x = most.right - most.left;
                    }
                    if (maximum_.height > 0.0f) {
                        info->ptMaxTrackSize.y = most.bottom - most.top;
                    }
                }
            }
            return 0;
        }
        case WM_SIZING:
            if (aspect_ > 0.0f && (GetWindowLongPtrW(hwnd_, GWL_STYLE) & WS_CHILD) == 0) {
                holdAspect(static_cast<UINT>(wParam), *reinterpret_cast<RECT*>(lParam));
                return TRUE;
            }
            break;
        case WM_DPICHANGED: {
            const UINT dpi = HIWORD(wParam);
            dpiScale_ = static_cast<float>(dpi == 0 ? kBaseDpi : dpi) / static_cast<float>(kBaseDpi);
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top, suggested->right - suggested->left,
                         suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
            rescale(true);
            if (listener_ != nullptr) {
                listener_->onScaleChanged(*this, dpiScale_);
            }
            return 0;
        }
        case WM_DPICHANGED_AFTERPARENT: {
            // An embedded window hears of a new monitor scale from its parent. The host owns the
            // child's size, so the window takes the new scale alone, and its listener asks the host
            // for the size that keeps the editor's layout.
            const UINT dpi = GetDpiForWindow(hwnd_);
            const float scale = static_cast<float>(dpi == 0 ? kBaseDpi : dpi) / static_cast<float>(kBaseDpi);
            if (scale != dpiScale_) {
                dpiScale_ = scale;
                rescale(true);
                if (listener_ != nullptr) {
                    listener_->onScaleChanged(*this, dpiScale_);
                }
            }
            return 0;
        }
        case WM_GETOBJECT: {
            // Answered only for UI Automation; anything else - an older client asking for
            // OBJID_CLIENT - falls through to the default, exactly as it did before.
            LRESULT provider = 0;
            if (detail::accessibilityGetObject(accessibility_, wParam, lParam, provider)) {
                return provider;
            }
            return DefWindowProcW(hwnd_, message, wParam, lParam);
        }
        case WM_ERASEBKGND:
            return 1;
        case WM_SETTINGCHANGE:
        case WM_SYSCOLORCHANGE:
        case WM_THEMECHANGED:
            // A contrast theme turned on or off reaches a top-level window as all three. An embedded
            // window hears them only if its host passes them on, which is why the tick asks too.
            followSystem();
            break;
        case WM_TIMER:
            if (wParam == kTickTimer) {
                followSystem();
                if (listener_ != nullptr) {
                    listener_->onTick(*this);
                }
            } else if (wParam == kFrameTimer) {
                if (scene_->animating() || scene_->needsPaint()) {
                    InvalidateRect(hwnd_, nullptr, FALSE);
                } else {
                    // Nothing to draw and nothing moving: the timer has done its work. Only WM_PAINT
                    // stopped it until 2026-11-11, and a scene that stops animating without damaging
                    // anything - a pending tooltip dismissed by a key, an element that just stops -
                    // never paints again, so the timer went on waking the host's UI thread some
                    // sixty times a second under an idle editor. WM_PAINT starts it again when a frame
                    // leaves more to draw.
                    KillTimer(hwnd_, kFrameTimer);
                    frameTimer_ = false;
                }
            }
            return 0;
        case WM_PAINT: {
            ValidateRect(hwnd_, nullptr);
            painting_ = true;
            static_cast<void>(renderFrame(frames_ == 0));
            painting_ = false;
            // AN ANIMATING SCENE ASKS FOR ITS NEXT FRAME THROUGH A TIMER, NOT BY RE-INVALIDATING HERE.
            // It re-invalidated until 2026-09-23, which kept a WM_PAINT pending for as long as anything
            // moved - and Windows generates WM_TIMER only when nothing else is pending, WM_PAINT
            // included, for every window on the thread. So while a meter showed level, the tick never
            // fired: Editor::poll() stopped (meters froze, the voice count stuck), the standalone's
            // host idle stopped, and in a plug-in the editor's edits stopped draining to the host. High
            // Wired Nerves measured it in their standalone with a chord held: the title bar their
            // onTick rewrites every 0.5 s froze for the whole hold. In a plug-in the editor shares the
            // HOST's UI thread, so the same pending paint starved the host's own timers too. With a
            // timer between frames the queue empties once a frame and every timer on the thread gets
            // its turn; the cost is that frames are paced by the system timer (15.6 ms unless some
            // process has raised its resolution) rather than by the display.
            // window_test's ui_window_an_animating_editor_leaves_every_timer_on_its_thread_running
            // holds it, with the editor embedded in a host window that runs a timer of its own.
            const bool more = scene_->animating() || scene_->needsPaint();
            if (more != frameTimer_) {
                if (more) {
                    SetTimer(hwnd_, kFrameTimer, USER_TIMER_MINIMUM, nullptr);
                } else {
                    KillTimer(hwnd_, kFrameTimer);
                }
                frameTimer_ = more;
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (!pointerInside_) {
                pointerInside_ = true;
                TRACKMOUSEEVENT track{};
                track.cbSize = sizeof(track);
                track.dwFlags = TME_LEAVE;
                track.hwndTrack = hwnd_;
                TrackMouseEvent(&track);
            }
            PointerEvent e = pointerAt(lParam, wParam);
            e.kind = PointerKind::Move;
            scene_->pointer(e);
            return 0;
        }
        case WM_MOUSELEAVE: {
            pointerInside_ = false;
            PointerEvent e;
            e.kind = PointerKind::Leave;
            e.scenePosition = {-1.0f, -1.0f};
            e.time = now();
            scene_->pointer(e);
            return 0;
        }
        case WM_LBUTTONDOWN:
            button(PointerKind::Down, PointerButton::Primary, lParam, wParam, 1);
            return 0;
        case WM_LBUTTONDBLCLK:
            button(PointerKind::Down, PointerButton::Primary, lParam, wParam, 2);
            return 0;
        case WM_LBUTTONUP:
            button(PointerKind::Up, PointerButton::Primary, lParam, wParam, 0);
            return 0;
        case WM_RBUTTONDOWN:
            button(PointerKind::Down, PointerButton::Secondary, lParam, wParam, 1);
            return 0;
        case WM_RBUTTONDBLCLK:
            button(PointerKind::Down, PointerButton::Secondary, lParam, wParam, 2);
            return 0;
        case WM_RBUTTONUP:
            button(PointerKind::Up, PointerButton::Secondary, lParam, wParam, 0);
            return 0;
        case WM_MBUTTONDOWN:
            button(PointerKind::Down, PointerButton::Middle, lParam, wParam, 1);
            return 0;
        case WM_MBUTTONDBLCLK:
            // With CS_DBLCLKS the second press of a double click arrives as this and not as a press.
            // Left and right were mapped; the middle and side buttons fell through to the system, so
            // the scene saw press, release, release, and a drag begun on a quick second press - panning
            // with the middle button - took no capture (found by reading, 2026-11-11).
            button(PointerKind::Down, PointerButton::Middle, lParam, wParam, 2);
            return 0;
        case WM_MBUTTONUP:
            button(PointerKind::Up, PointerButton::Middle, lParam, wParam, 0);
            return 0;
        case WM_XBUTTONDOWN:
            button(PointerKind::Down, GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? PointerButton::Back : PointerButton::Forward, lParam,
                   GET_KEYSTATE_WPARAM(wParam), 1);
            return TRUE;
        case WM_XBUTTONDBLCLK:
            button(PointerKind::Down, GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? PointerButton::Back : PointerButton::Forward, lParam,
                   GET_KEYSTATE_WPARAM(wParam), 2);
            return TRUE;
        case WM_XBUTTONUP:
            button(PointerKind::Up, GET_XBUTTON_WPARAM(wParam) == XBUTTON1 ? PointerButton::Back : PointerButton::Forward, lParam,
                   GET_KEYSTATE_WPARAM(wParam), 0);
            return TRUE;
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL: {
            POINT p{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
            ScreenToClient(hwnd_, &p);
            const WPARAM keys = GET_KEYSTATE_WPARAM(wParam);
            PointerEvent e = pointerAt(MAKELPARAM(p.x, p.y), keys);
            // Shift and Ctrl as the message's own key flags have them, which is what turns a wheel
            // sideways. A posted wheel carries them there and nowhere else: the thread's key state
            // is whatever the keyboard last said. Real input agrees with both. Alt has no flag, so
            // it stays the keyboard state's.
            e.modifiers.shift = (keys & MK_SHIFT) != 0;
            e.modifiers.control = (keys & MK_CONTROL) != 0;
            e.modifiers.command = e.modifiers.control;
            e.kind = PointerKind::Wheel;
            const float steps = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA);
            if (message == WM_MOUSEWHEEL) {
                e.wheelY = steps;
            } else {
                e.wheelX = steps;
            }
            scene_->pointer(e);
            return 0;
        }
        case WM_CAPTURECHANGED:
            if (reinterpret_cast<HWND>(lParam) != hwnd_ && buttonsHeld_ != 0) {
                buttonsHeld_ = 0;
                scene_->cancelPointer();
            }
            return 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            if (hostKeyboard_) return DefWindowProcW(hwnd_, message, wParam, lParam);
            KeyEvent e;
            e.kind = (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) ? KeyKind::Down : KeyKind::Up;
            e.key = mapKey(wParam, lParam);
            e.modifiers = currentModifiers();
            e.repeat = e.kind == KeyKind::Down && (lParam & (1 << 30)) != 0;
            e.time = now();
            if (listener_ != nullptr && listener_->onKey(*this, e)) {
                return 0; // the owner's shortcut: neither the scene nor the system sees it
            }
            scene_->key(e);
            if (message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) {
                return DefWindowProcW(hwnd_, message, wParam, lParam);
            }
            return 0;
        }
        case WM_CHAR: {
            if (hostKeyboard_) return DefWindowProcW(hwnd_, message, wParam, lParam);
            const auto unit = static_cast<std::uint32_t>(wParam);
            std::uint32_t cp = unit;
            if (unit >= 0xd800 && unit <= 0xdbff) {
                highSurrogate_ = unit;
                return 0;
            }
            if (unit >= 0xdc00 && unit <= 0xdfff) {
                if (highSurrogate_ == 0) {
                    return 0;
                }
                cp = 0x10000 + ((highSurrogate_ - 0xd800) << 10) + (unit - 0xdc00);
                highSurrogate_ = 0;
            }
            if (cp < 0x20 || cp == 0x7f) {
                return 0; // control characters arrive as key events
            }
            KeyEvent e;
            e.kind = KeyKind::Text;
            // The system has decided this is text: it posts nothing at or above 0x20 for a chord. What is
            // held with it is how the character was typed, and AltGr - which types @ and the braces on a
            // German keyboard and every accented letter on a Polish one - reads as Control with Alt
            // here. Passed on as a chord, the text fields refused the character (found by reading,
            // 2026-11-11). A key-down still says exactly what is held, AltGr as Control with Alt
            // included: whoever reads a shortcut from one tests Control without Alt, as the fields do.
            e.modifiers = currentModifiers();
            e.modifiers.control = false;
            e.modifiers.command = false;
            e.modifiers.alt = false;
            e.time = now();
            encodeUtf8(cp, e.text);
            if (listener_ != nullptr && listener_->onKey(*this, e)) {
                return 0;
            }
            scene_->key(e);
            return 0;
        }
        case WM_SYSCOMMAND: {
            // The system keeps the low four bits of the command for itself.
            const auto id = static_cast<UINT>(wParam & 0xFFF0u);
            if (listener_ != nullptr && id >= menuId(0) && id < menuId(kMaxMenuCommands)) {
                listener_->onMenuCommand(*this, (id - menuId(0)) / kMenuIdStride);
                return 0;
            }
            break;
        }
        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                applyCursor(scene_->cursor());
                return TRUE;
            }
            break;
        case WM_GETDLGCODE:
            if (hostKeyboard_) return 0;
            return DLGC_WANTALLKEYS | DLGC_WANTARROWS | DLGC_WANTCHARS | DLGC_WANTTAB;
        case WM_KILLFOCUS:
            scene_->cancelPointer();
            return 0;
        case WM_CLOSE:
            if (listener_ == nullptr || listener_->onCloseRequested(*this)) {
                DestroyWindow(hwnd_);
            }
            return 0;
        case WM_DESTROY:
            teardown();
            SetWindowLongPtrW(hwnd_, GWLP_USERDATA, 0);
            hwnd_ = nullptr;
            return 0;
        default:
            break;
        }
        return DefWindowProcW(hwnd_, message, wParam, lParam);
    }

    static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lParam);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
            auto* self = static_cast<Win32Window*>(create->lpCreateParams);
            self->hwnd_ = hwnd;
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        auto* self = reinterpret_cast<Win32Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (self == nullptr || self->hwnd_ != hwnd) {
            return DefWindowProcW(hwnd, message, wParam, lParam);
        }
        return self->handle(message, wParam, lParam);
    }

    /// A menu command's system-menu id: below the system's own (SC_SIZE, 0xF000) and with the low
    /// four bits clear, which WM_SYSCOMMAND reserves.
    static constexpr UINT kMenuIdBase = 0x0100u;
    static constexpr UINT kMenuIdStride = 0x10u;
    [[nodiscard]] static constexpr UINT menuId(std::uint32_t command) noexcept { return kMenuIdBase + command * kMenuIdStride; }
    static_assert(kMenuIdBase + kMaxMenuCommands * kMenuIdStride <= 0xF000u);

    Scene* scene_;
    gpu::Renderer* renderer_;
    std::unique_ptr<gpu::RenderTarget> target_;
    DisplayList list_;
    bool menuAllowed_ = false;   ///< a top-level window with a title bar: its menu takes commands
    bool menuSeparated_ = false; ///< the separator above the first command is in
    bool fullFramesOnly_ = false;
    bool printStats_ = false;
    WindowListener* listener_ = nullptr;
    HWND hwnd_ = nullptr;
    float dpiScale_ = 1.0f; ///< device pixels per device-independent pixel of the monitor
    float zoom_ = 1.0f;     ///< the magnification of content_, 1 without one
    std::uint32_t pixelWidth_ = 1;
    std::uint32_t pixelHeight_ = 1;
    Size minimum_;
    Size maximum_{};   ///< an axis at zero is unlimited
    float aspect_ = 0.0f; ///< the client width over height held while dragging; 0 = free
    Size content_{};   ///< the scene's size when the window zooms it
    std::uint32_t buttonsHeld_ = 0;
    std::uint32_t highSurrogate_ = 0;
    bool pointerInside_ = false;
    bool hostKeyboard_ = false;
    bool open_ = false;
    bool comReady_ = false;  ///< the thread has an apartment the file dialogs can run in
    bool oleOwned_ = false;  ///< this window initialised OLE and owes an OleUninitialize
    bool dialogRunning_ = false;
    bool tornDown_ = false;
    /// False once the window is gone; a dialog's modal loop holds a copy to find that out.
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
    IDropTarget* dropTarget_ = nullptr;
    detail::AccessibilityBridge* accessibility_ = nullptr;
    std::vector<std::pair<FileDialogRequest, FileDialogCallback>> pendingDialogs_;
    std::vector<std::string> dragPaths_; ///< the drag asked for, waiting for its message
    FileDragCallback dragDone_;
    bool dragPending_ = false;
    bool dragRunning_ = false; ///< inside the drag's modal loop
    bool vsync_ = true;
    bool frameTimer_ = false; ///< kFrameTimer is armed: the scene was still animating after its last frame
    bool painting_ = false;   ///< inside WM_PAINT's frame, where requestFrame() must not invalidate
    std::uint64_t frames_ = 0;
    std::uint64_t failedFrames_ = 0;
    bool renderFailing_ = false;  ///< the last frame failed: the next is whole, and not before renderRetryAt_
    double renderRetryAt_ = 0.0;
    static constexpr double kRenderRetrySeconds = 0.25;
    gpu::FrameStats stats_;
};

} // namespace

namespace detail {

namespace {

/// The window procedure of the class `name` registered against `instance`, or null when none is.
WNDPROC registeredProcedure(HINSTANCE instance, const wchar_t* name) noexcept {
    WNDCLASSEXW existing{};
    existing.cbSize = sizeof(existing);
    return GetClassInfoExW(instance, name, &existing) != 0 ? existing.lpfnWndProc : nullptr;
}

} // namespace

base::Status registerWindowClass(const WNDCLASSEXW& windowClass) {
    const WNDPROC found = registeredProcedure(windowClass.hInstance, windowClass.lpszClassName);
    if (found == windowClass.lpfnWndProc) {
        return base::Status::success();
    }
    if (found != nullptr) {
        // Left by a module that is gone, so it has no windows: its owner could not have unloaded
        // with windows alive and survived. If it has some all the same, that is reported.
        if (UnregisterClassW(windowClass.lpszClassName, windowClass.hInstance) == 0) {
            return windowError("A window class under this module's name runs another procedure and could not be "
                               "unregistered");
        }
    }
    if (RegisterClassExW(&windowClass) == 0) {
        // Someone registered the name between the check and here: it is usable only if it now runs
        // the procedure asked for. No test reaches this branch (it needs another thread to register
        // in that gap), and the window's static keeps Keel's own calls out of it.
        if (GetLastError() != ERROR_CLASS_ALREADY_EXISTS ||
            registeredProcedure(windowClass.hInstance, windowClass.lpszClassName) != windowClass.lpfnWndProc) {
            return windowError("RegisterClassEx failed for this module's window class");
        }
    }
    return base::Status::success();
}

} // namespace detail

base::Result<std::unique_ptr<Window>> Window::create(const base::NonRealtime& nrt, const WindowOptions& options, Scene& scene,
                                                     gpu::Renderer& renderer) {
    static_cast<void>(nrt);
    auto window = std::make_unique<Win32Window>(scene, renderer, options.vsync);
    KEEL_TRY(window->init(options));
    return std::unique_ptr<Window>(std::move(window));
}

void prepareThread() noexcept {
    // Not paired with an OleUninitialize: the apartment is meant to last as long as the thread,
    // which is the point of asking for it before anything else runs.
    static_cast<void>(OleInitialize(nullptr));
}

bool pumpMessages(bool wait) {
    MSG msg;
    if (wait) {
        if (GetMessageW(&msg, nullptr, 0, 0) <= 0) {
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

void runUntilClosed(Window& window) {
    while (window.isOpen()) {
        if (!pumpMessages(true)) {
            return;
        }
    }
}

double now() noexcept { return static_cast<double>(base::monotonicNanos()) / 1.0e9; }

float systemScale() noexcept {
    const UINT dpi = GetDpiForSystem();
    return static_cast<float>(dpi == 0 ? kBaseDpi : dpi) / static_cast<float>(kBaseDpi);
}

WorkArea workArea(void* window) noexcept {
    HWND beside = static_cast<HWND>(window);
    // Measured in the window's own context: a thread may run in another one (mixed-mode DPI), and
    // the monitor's rectangles come back in the context of the thread that asks.
    DPI_AWARENESS_CONTEXT previous = nullptr;
    if (beside != nullptr) {
        if (const DPI_AWARENESS_CONTEXT own = GetWindowDpiAwarenessContext(beside); own != nullptr) {
            previous = SetThreadDpiAwarenessContext(own);
        }
    } else {
        beside = GetActiveWindow();
    }
    // The primary monitor is the one at the desk's origin.
    const HMONITOR monitor = beside != nullptr ? MonitorFromWindow(beside, MONITOR_DEFAULTTONEAREST)
                                               : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const bool known = monitor != nullptr && GetMonitorInfoW(monitor, &info) != FALSE;
    if (previous != nullptr) {
        SetThreadDpiAwarenessContext(previous);
    }
    if (!known || info.rcWork.right <= info.rcWork.left || info.rcWork.bottom <= info.rcWork.top) {
        return {};
    }
    return {static_cast<std::uint32_t>(info.rcWork.right - info.rcWork.left),
            static_cast<std::uint32_t>(info.rcWork.bottom - info.rcWork.top)};
}

ClientArea parentClientArea(void* window) noexcept {
    const HWND child = static_cast<HWND>(window);
    if (child == nullptr || IsWindow(child) == FALSE) {
        return {};
    }
    // GetAncestor, not GetParent: a top-level window's GetParent is its owner, which is no frame.
    const HWND parent = GetAncestor(child, GA_PARENT);
    if (parent == nullptr || parent == GetDesktopWindow()) {
        return {};
    }
    // In the child's own context, as workArea measures: a client rectangle comes back in the context
    // of the thread that asks, and a host's thread may be in another one when a tick arrives.
    DPI_AWARENESS_CONTEXT previous = nullptr;
    if (const DPI_AWARENESS_CONTEXT own = GetWindowDpiAwarenessContext(child); own != nullptr) {
        previous = SetThreadDpiAwarenessContext(own);
    }
    RECT client{};
    const bool known = GetClientRect(parent, &client) != FALSE;
    if (previous != nullptr) {
        SetThreadDpiAwarenessContext(previous);
    }
    if (!known || client.right <= client.left || client.bottom <= client.top) {
        return {};
    }
    return {static_cast<std::uint32_t>(client.right - client.left), static_cast<std::uint32_t>(client.bottom - client.top)};
}

namespace {

/// What setSystemPreferencesForTesting set: bit 0 while one is set, bit 1 its high contrast.
std::atomic<std::uint32_t> gPreferencesForTesting{0};

} // namespace

SystemPreferences systemPreferences() noexcept {
    SystemPreferences asked;
    if (const std::uint32_t set = gPreferencesForTesting.load(std::memory_order_acquire); (set & 1u) != 0) {
        asked.highContrast = (set & 2u) != 0;
        return asked;
    }
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    asked.highContrast = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) != FALSE &&
                         (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
    return asked;
}

void setSystemPreferencesForTesting(std::optional<SystemPreferences> preferences) noexcept {
    gPreferencesForTesting.store(preferences.has_value() ? 1u | (preferences->highContrast ? 2u : 0u) : 0u, std::memory_order_release);
}

} // namespace keel::ui::platform
