// Win32 windows: creation (top-level and embedded), scale and size, rendering into the swap
// chain, native input translated into scene events, keyboard focus, resizing and closing, and
// the platform services of M38: files dragged onto a window and the native file dialogs.
// Windows are created hidden; messages are sent directly, and the drag is driven through the
// module's own drop target with a data object standing in for the desktop, so no desktop
// interaction happens. The dialog itself is modal and needs a person, so it waits behind
// KEEL_TEST_FILE_DIALOG.

#include <keel/image/image.hpp>
#include <keel/testing/test.hpp>
#include <keel/ui/platform/window.hpp>

#include "windows/win32_support.hpp" // the module's own drop target, for the drag below

#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <windows.h>

#include <shlobj_core.h> // DROPFILES, the shape a dragged file list has

using namespace keel;
using namespace keel::ui;

namespace {

class Probe final : public Element {
public:
    Size measure(const BoxConstraints& constraints) override { return constraints.constrain({60.0f, 40.0f}); }
    void paint(Painter& painter) override { painter.fillRect(localBounds(), Color::white()); }
    bool onPointer(const PointerEvent& e) override {
        events.push_back(e);
        return e.kind == PointerKind::Down || e.kind == PointerKind::Up || e.kind == PointerKind::Move;
    }
    bool onKey(const KeyEvent& e) override {
        keys.push_back(e);
        return e.kind == KeyKind::Text;
    }
    std::vector<PointerEvent> events;
    std::vector<KeyEvent> keys;
};

class Listener final : public platform::WindowListener {
public:
    bool onCloseRequested(platform::Window&) override {
        ++closeRequests;
        return allowClose;
    }
    void onResized(platform::Window&, Size size) override { lastSize = size; }
    void onTick(platform::Window&) override { ++ticks; }
    void onMenuCommand(platform::Window&, std::uint32_t command) override { commands.push_back(command); }
    bool onKey(platform::Window&, const KeyEvent&) override {
        ++keys;
        return takeKeys;
    }
    int closeRequests = 0;
    int ticks = 0;
    bool allowClose = true;
    Size lastSize;
    std::vector<std::uint32_t> commands;
    int keys = 0;
    bool takeKeys = false;
};

/// A data object carrying file paths as CF_HDROP, which is what the desktop hands a drop target.
/// Everything else an IDataObject can be asked for is refused, as a real shell drag's is for the
/// formats it does not carry.
class FileList final : public IDataObject {
public:
    explicit FileList(std::vector<std::wstring> paths) : paths_(std::move(paths)) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (out == nullptr) {
            return E_POINTER;
        }
        if (IsEqualIID(riid, __uuidof(IUnknown)) || IsEqualIID(riid, __uuidof(IDataObject))) {
            *out = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(++refs_); }
    ULONG STDMETHODCALLTYPE Release() override {
        const long left = --refs_;
        if (left == 0) {
            delete this;
        }
        return static_cast<ULONG>(left);
    }

    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* format, STGMEDIUM* medium) override {
        if (format == nullptr || medium == nullptr || format->cfFormat != CF_HDROP) {
            return DV_E_FORMATETC;
        }
        // DROPFILES, then the paths one after another, the list ended by a second terminator.
        std::size_t characters = 1;
        for (const std::wstring& p : paths_) {
            characters += p.size() + 1;
        }
        const std::size_t bytes = sizeof(DROPFILES) + characters * sizeof(wchar_t);
        HGLOBAL handle = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (handle == nullptr) {
            return E_OUTOFMEMORY;
        }
        auto* header = static_cast<DROPFILES*>(GlobalLock(handle));
        *header = DROPFILES{};
        header->pFiles = sizeof(DROPFILES);
        header->fWide = TRUE;
        auto* text = reinterpret_cast<wchar_t*>(reinterpret_cast<std::byte*>(header) + sizeof(DROPFILES));
        for (const std::wstring& p : paths_) {
            std::memcpy(text, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
            text += p.size() + 1;
        }
        *text = L'\0';
        GlobalUnlock(handle);
        medium->tymed = TYMED_HGLOBAL;
        medium->hGlobal = handle;
        medium->pUnkForRelease = nullptr;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* format) override {
        return format != nullptr && format->cfFormat == CF_HDROP ? S_OK : DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    std::atomic<long> refs_{1};
    std::vector<std::wstring> paths_;
};

/// Records what the drop target reports and answers as the window would.
class RecordingSink final : public platform::detail::DropSink {
public:
    bool fileDrag(DropKind kind, POINT screen, const std::vector<std::string>& paths) override {
        kinds.push_back(kind);
        points.push_back(screen);
        last = paths;
        return take;
    }
    std::vector<DropKind> kinds;
    std::vector<POINT> points;
    std::vector<std::string> last;
    bool take = true;
};

struct Rig {
    base::NonRealtime nrt;
    std::unique_ptr<gpu::Renderer> renderer;
    Scene scene;
    std::unique_ptr<platform::Window> window;
    Probe* probe = nullptr;
    Listener listener;

    explicit Rig(const platform::WindowOptions& options) {
        gpu::RendererOptions ro;
        ro.backend = gpu::Backend::Software;
        auto created = gpu::Renderer::create(nrt, ro);
        if (!created.ok()) {
            return;
        }
        renderer = std::move(created.value());
        probe = &scene.root().emplace<Probe>();
        probe->setFocusable(true);
        auto w = platform::Window::create(nrt, options, scene, *renderer);
        if (w.ok()) {
            window = std::move(w.value());
            window->setListener(&listener);
        }
    }
    [[nodiscard]] HWND hwnd() const { return static_cast<HWND>(window->nativeHandle()); }
    LPARAM at(float x, float y) const {
        const float s = window->scale();
        return MAKELPARAM(static_cast<int>(x * s), static_cast<int>(y * s));
    }
};

platform::WindowOptions hiddenOptions() {
    platform::WindowOptions o;
    o.title = "Keel test";
    o.size = {200.0f, 120.0f};
    o.visible = false;
    return o;
}

/// A file made for a drag test and removed with it, since a drag refuses paths that name nothing.
/// The process id is in the name: other sessions' gates run this binary at the same time.
struct TempFile {
    explicit TempFile(const std::wstring& name) {
        wchar_t directory[MAX_PATH + 1] = {};
        GetTempPathW(MAX_PATH, directory);
        path = std::wstring(directory) + L"keel drag " + std::to_wstring(GetCurrentProcessId()) + L" " + name;
        HANDLE handle = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (handle != INVALID_HANDLE_VALUE) {
            DWORD written = 0;
            made = WriteFile(handle, "RIFF", 4, &written, nullptr) != FALSE;
            CloseHandle(handle);
        }
    }
    ~TempFile() { DeleteFileW(path.c_str()); }
    TempFile(const TempFile&) = delete;
    TempFile& operator=(const TempFile&) = delete;
    [[nodiscard]] std::string utf8() const { return platform::detail::narrow(path.c_str()); }
    std::wstring path;
    bool made = false;
};

/// While it lives, the window reads the drag button as `held` says, and a drag it decides to start
/// runs the stand-in below instead of the platform's. A test can therefore never start a real drag
/// of its files - not even when a guard in front of the drag regresses - whatever the person at
/// this machine is doing with the mouse meanwhile.
struct DragStandIns {
    static inline int started = 0;              ///< drags the window decided to start
    static inline std::vector<std::string> paths; ///< what the last one carried
    static inline bool takes = false;           ///< whether something "took" it

    static bool held() noexcept { return true; }
    static bool notHeld() noexcept { return false; }
    static bool run(const std::vector<std::string>& carried) {
        ++started;
        paths = carried;
        return takes;
    }

    explicit DragStandIns(bool buttonHeld)
        : probe(platform::detail::replacePrimaryButtonProbe(buttonHeld ? &held : &notHeld)),
          runner(platform::detail::replaceFileDragRunner(&run)) {
        started = 0;
        paths.clear();
        takes = false;
    }
    ~DragStandIns() {
        static_cast<void>(platform::detail::replacePrimaryButtonProbe(probe));
        static_cast<void>(platform::detail::replaceFileDragRunner(runner));
    }
    DragStandIns(const DragStandIns&) = delete;
    DragStandIns& operator=(const DragStandIns&) = delete;
    platform::detail::ButtonProbe probe;
    platform::detail::FileDragRunner runner;
};

/// How many PointerKind::Cancel events the probe has heard.
int cancelsHeard(const Probe& probe) {
    int n = 0;
    for (const PointerEvent& e : probe.events) {
        n += e.kind == PointerKind::Cancel ? 1 : 0;
    }
    return n;
}

} // namespace

KEEL_TEST(ui_window_creates_and_renders) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.renderer != nullptr);
    KEEL_REQUIRE(rig.window != nullptr);
    KEEL_CHECK(rig.window->nativeHandle() != nullptr);
    KEEL_CHECK(rig.window->isOpen());
    KEEL_CHECK(rig.window->scale() > 0.5f && rig.window->scale() < 5.0f);
    KEEL_CHECK_NEAR(rig.window->size().width, 200.0f, 1.0f);
    KEEL_CHECK_NEAR(rig.window->size().height, 120.0f, 1.0f);
    KEEL_CHECK_NEAR(rig.scene.size().width, rig.window->size().width, 1e-3f);
    KEEL_CHECK(platform::pumpMessages(false));
    KEEL_CHECK(rig.window->renderFrame(true));
    KEEL_CHECK_EQ(rig.window->frameCount(), std::uint64_t{1});
    KEEL_CHECK(rig.window->lastFrameStats().instances >= 1u);
    KEEL_CHECK(!rig.window->renderFrame(false)); // nothing changed
    rig.probe->requestPaint();
    KEEL_CHECK(rig.window->renderFrame(false));
    KEEL_CHECK(rig.scene.root().child(0).bounds().width > 0.0f);
    // The probe's repaint rendered and presented its rectangle (plus the damage slack) only.
    const gpu::FrameStats& partial = rig.window->lastFrameStats();
    KEEL_CHECK(partial.partial);
    KEEL_CHECK(partial.region.width < static_cast<std::int32_t>(200.0f * rig.window->scale()));
    KEEL_CHECK(partial.region.height <= static_cast<std::int32_t>(std::ceil(44.0f * rig.window->scale())));
    KEEL_CHECK(rig.window->renderFrame(true)); // forced: the whole window
    KEEL_CHECK_FALSE(rig.window->lastFrameStats().partial);
    rig.window->setTitle("Renamed");
    wchar_t title[32] = {};
    GetWindowTextW(rig.hwnd(), title, 32);
    KEEL_CHECK(std::wstring(title) == L"Renamed");
}

namespace {

/// What a meter with level to show does: animates, and repaints on every tick.
class Pulse final : public Element {
public:
    Size measure(const BoxConstraints& constraints) override { return constraints.constrain({60.0f, 40.0f}); }
    void paint(Painter& painter) override {
        painter.fillRect(localBounds(), Color{level_, level_, level_, 1.0f});
    }
    void tick(double now, double) override {
        level_ = static_cast<float>(0.5 + 0.5 * std::sin(now * 6.0));
        requestPaint();
    }

private:
    float level_ = 0.0f;
};

int gHostTimerTicks = 0;

LRESULT CALLBACK hostWindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_TIMER) {
        ++gHostTimerTicks;
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

} // namespace

// While anything animates - a meter showing level is enough - the editor must leave every timer on
// its thread running. Windows generates WM_TIMER only when nothing else is pending for the thread,
// WM_PAINT included, and until 2026-09-23 an animating Keel window re-invalidated itself after
// every frame, so a paint was always pending: its own tick stopped (Editor::poll(), a plug-in's
// edits to its host) and, in a plug-in, so did the HOST's timers on the same thread. High Wired
// Nerves measured the first in their standalone. This is the plug-in case: an editor embedded in a
// host window that runs a timer of its own. The host is shown - a hidden window is never painted,
// so it cannot show the fault - but off-screen, as a tool window that never activates, so nothing
// appears on the screen or the taskbar. The pump is the test's own and bounded by time: with the
// old code the queue never empties, and platform::pumpMessages(false) would not return. Frames are
// presented without vsync, because the display is not what this measures and while the session is
// locked Windows holds each vsync present about 100 ms: on 2026-09-24 every run then read 6 frames
// and 4 ticks of each timer in 0.6 s, starving nothing and failing every gate on the machine
// (EARTHQUAKE found it). Without vsync the same locked session reads 23 frames and 21 ticks, and the
// old re-invalidation still reads 0 ticks, beside some ten thousand frames.
KEEL_TEST(ui_window_an_animating_editor_leaves_every_timer_on_its_thread_running) {
    base::NonRealtime nrt;
    gpu::RendererOptions ro;
    ro.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, ro);
    KEEL_REQUIRE(renderer.ok());

    WNDCLASSW hostClass{};
    hostClass.lpfnWndProc = hostWindowProc;
    hostClass.hInstance = GetModuleHandleW(nullptr);
    hostClass.lpszClassName = L"KeelTestTimerHost";
    static_cast<void>(RegisterClassW(&hostClass)); // already registered by an earlier run is fine
    const HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"KeelTestTimerHost", L"host",
                                      WS_POPUP | WS_CLIPCHILDREN, -20000, -20000, 240, 160, nullptr, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(host != nullptr);
    ShowWindow(host, SW_SHOWNOACTIVATE);

    Scene scene;
    Pulse& pulse = scene.root().emplace<Pulse>();
    pulse.setAnimating(true); // for ever, as a meter does while there is level
    platform::WindowOptions options = hiddenOptions();
    options.parent = host;
    options.size = {120.0f, 80.0f};
    options.visible = true;
    options.tickIntervalMs = 10;
    options.vsync = false;
    auto created = platform::Window::create(nrt, options, scene, *renderer.value());
    KEEL_REQUIRE(created.ok());
    platform::Window& window = *created.value();
    Listener listener;
    window.setListener(&listener);

    gHostTimerTicks = 0;
    SetTimer(host, 7, 10, nullptr);
    // The first expose, which a host gives the editor when it shows it: this child, created visible
    // inside an already shown popup, was measured to receive none on its own (no frame in 0.6 s under
    // the old code or the new), and without one nothing ever starts the animation.
    InvalidateRect(static_cast<HWND>(window.nativeHandle()), nullptr, FALSE);
    const std::uint64_t framesBefore = window.frameCount();
    const double start = platform::now();
    MSG msg;
    while (platform::now() - start < 0.6) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE) && platform::now() - start < 0.6) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(1);
    }
    KillTimer(host, 7);
    const std::uint64_t frames = window.frameCount() - framesBefore;
    std::printf("    in 0.6 s of animation: %llu frames, %d editor ticks, %d host timer ticks\n",
                static_cast<unsigned long long>(frames), listener.ticks, gHostTimerTicks);
    KEEL_CHECK(frames >= 5u);          // it still animated
    KEEL_CHECK(listener.ticks >= 5);   // the editor's tick ran: poll(), edits to the host
    KEEL_CHECK(gHostTimerTicks >= 5);  // and so did the host's own timer
    window.close();
    DestroyWindow(host);
}

KEEL_TEST(ui_window_translates_input) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.scene.layoutIfNeeded();
    const HWND hwnd = rig.hwnd();
    SendMessageW(hwnd, WM_MOUSEMOVE, 0, rig.at(10.0f, 10.0f));
    KEEL_REQUIRE(!rig.probe->events.empty());
    KEEL_CHECK(rig.probe->hovered());
    KEEL_CHECK(rig.scene.hovered() == rig.probe);
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, rig.at(12.0f, 8.0f));
    const PointerEvent& down = rig.probe->events.back();
    KEEL_CHECK(down.kind == PointerKind::Down);
    KEEL_CHECK(down.button == PointerButton::Primary);
    KEEL_CHECK(down.isDown(PointerButton::Primary));
    KEEL_CHECK(std::abs(down.position.x - 12.0f) < 1.0f);
    KEEL_CHECK(std::abs(down.position.y - 8.0f) < 1.0f);
    KEEL_CHECK_EQ(down.clickCount, 1u);
    KEEL_CHECK(rig.probe->pressed());
    KEEL_CHECK(rig.scene.focused() == rig.probe); // a click focuses
    SendMessageW(hwnd, WM_LBUTTONUP, 0, rig.at(12.0f, 8.0f));
    KEEL_CHECK(rig.probe->events.back().kind == PointerKind::Up);
    KEEL_CHECK(!rig.probe->pressed());
    SendMessageW(hwnd, WM_LBUTTONDBLCLK, MK_LBUTTON, rig.at(12.0f, 8.0f));
    KEEL_CHECK_EQ(rig.probe->events.back().clickCount, 2u);
    SendMessageW(hwnd, WM_LBUTTONUP, 0, rig.at(12.0f, 8.0f));
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA * 2), 0);
    // The wheel carries screen coordinates; with lParam 0 the point is converted, which may land
    // outside the hidden window: only the delta can be checked when the probe received it.
    for (const PointerEvent& e : rig.probe->events) {
        if (e.kind == PointerKind::Wheel) {
            KEEL_CHECK_NEAR(e.wheelY, 2.0f, 1e-6f);
        }
    }
    SendMessageW(hwnd, WM_MOUSELEAVE, 0, 0);
    KEEL_CHECK(rig.scene.hovered() == nullptr);

    // Keys: a Tab reaches the scene as Key::Tab; typed text arrives as UTF-8.
    SendMessageW(hwnd, WM_KEYDOWN, VK_TAB, 0);
    KEEL_REQUIRE(!rig.probe->keys.empty());
    KEEL_CHECK(rig.probe->keys.back().key == Key::Tab);
    KEEL_CHECK(rig.probe->keys.back().kind == KeyKind::Down);
    SendMessageW(hwnd, WM_KEYDOWN, 'K', 0);
    KEEL_CHECK(rig.probe->keys.back().key == Key::K);
    SendMessageW(hwnd, WM_CHAR, static_cast<WPARAM>(L'k'), 0);
    KEEL_CHECK(rig.probe->keys.back().kind == KeyKind::Text);
    KEEL_CHECK(std::string(rig.probe->keys.back().text) == "k");
    SendMessageW(hwnd, WM_CHAR, static_cast<WPARAM>(0x00e9), 0); // e-acute
    KEEL_CHECK(std::string(rig.probe->keys.back().text) == "\xC3\xA9");
    SendMessageW(hwnd, WM_CHAR, static_cast<WPARAM>(0xD83D), 0); // surrogate pair: one text event
    const std::size_t before = rig.probe->keys.size();
    SendMessageW(hwnd, WM_CHAR, static_cast<WPARAM>(0xDE00), 0);
    KEEL_CHECK_EQ(rig.probe->keys.size(), before + 1);
    KEEL_CHECK(std::string(rig.probe->keys.back().text) == "\xF0\x9F\x98\x80");
    SendMessageW(hwnd, WM_CHAR, 0x08, 0); // control characters do not become text
    KEEL_CHECK_EQ(rig.probe->keys.size(), before + 1);
    KEEL_CHECK_EQ(SendMessageW(hwnd, WM_GETDLGCODE, 0, 0) & DLGC_WANTALLKEYS, static_cast<LRESULT>(DLGC_WANTALLKEYS));
}

namespace {

/// A renderer that draws nothing and fails when told to: what a window does about a frame that could
/// not be drawn is the window's, and no real renderer fails on demand.
class FailingRenderer final : public gpu::Renderer {
public:
    class Target final : public gpu::RenderTarget {
    public:
        std::uint32_t width() const noexcept override { return w; }
        std::uint32_t height() const noexcept override { return h; }
        std::uint32_t w = 0;
        std::uint32_t h = 0;
    };

    base::Result<std::unique_ptr<gpu::RenderTarget>> createOffscreenTarget(std::uint32_t width, std::uint32_t height) override {
        auto target = std::make_unique<Target>();
        target->w = width;
        target->h = height;
        return std::unique_ptr<gpu::RenderTarget>(std::move(target));
    }
    base::Result<std::unique_ptr<gpu::RenderTarget>> createWindowTarget(void*, std::uint32_t width, std::uint32_t height) override {
        return createOffscreenTarget(width, height);
    }
    base::Status resizeTarget(gpu::RenderTarget& target, std::uint32_t width, std::uint32_t height) override {
        ++resizes;
        if (failResize) {
            return fault;
        }
        static_cast<Target&>(target).w = width;
        static_cast<Target&>(target).h = height;
        return {};
    }
    base::Result<ImageId> createImage(const image::Image&) override { return fault; }
    base::Status updateImage(ImageId, const image::Image&) override { return fault; }
    void destroyImage(ImageId) override {}
    void setGlyphRasterizer(text::GlyphRasterizer*) noexcept override {}
    base::Status render(const DisplayList&, gpu::RenderTarget&, const gpu::RenderParams& params) override {
        ++renders;
        lastWasPartial = params.region.has_value();
        return failRender ? base::Status{fault} : base::Status{};
    }
    base::Status present(gpu::RenderTarget&, bool) override {
        ++presents;
        return failPresent ? base::Status{fault} : base::Status{};
    }
    base::Result<image::Image> readback(gpu::RenderTarget&) override { return fault; }
    void finish() override {}
    const gpu::FrameStats& lastFrameStats() const noexcept override { return stats; }
    const char* adapterName() const noexcept override { return "a renderer that fails on demand"; }
    gpu::Backend backend() const noexcept override { return gpu::Backend::Software; }

    base::Error fault = base::makeError(base::Domain::Ui, static_cast<std::uint32_t>(gpu::GpuFault::DeviceLost), "lost, says the test");
    bool failRender = false;
    bool failPresent = false;
    bool failResize = false;
    int renders = 0;
    int presents = 0;
    int resizes = 0;
    bool lastWasPartial = false;
    gpu::FrameStats stats;
};

class HealthListener final : public platform::WindowListener {
public:
    void onRenderFailed(platform::Window&, const base::Error& error) override {
        ++failed;
        last = error;
    }
    void onRenderRestored(platform::Window&) override { ++restored; }
    int failed = 0;
    int restored = 0;
    base::Error last;
};

} // namespace

// A frame that cannot be drawn. Until 2026-11-11 the window spent the scene's damage, dropped the
// renderer's error without a word and stayed on its last picture; a frame that was drawn and could not
// be shown counted as a frame. Now the frame is owed: the scene is damaged again, the owner hears of it
// once, the window tries again four times a second and not sixty, and the frame that finally works is
// a whole one.
KEEL_TEST(ui_window_a_frame_that_fails_is_owed_told_of_once_and_tried_again_whole) {
    base::NonRealtime nrt;
    FailingRenderer renderer;
    Scene scene;
    Probe& probe = scene.root().emplace<Probe>();
    auto created = platform::Window::create(nrt, hiddenOptions(), scene, renderer);
    KEEL_REQUIRE(created.ok());
    platform::Window& window = *created.value();
    HealthListener listener;
    window.setListener(&listener);
    scene.layoutIfNeeded();
    // Sixty seconds is a bound no scheduler delay reaches; each wait ends on what it waits for.
    auto until = [&](auto&& done) {
        const double start = platform::now();
        while (!done() && platform::now() - start < 60.0) {
            static_cast<void>(window.renderFrame(false));
            Sleep(5);
        }
        return done();
    };

    KEEL_REQUIRE(window.renderFrame(true));
    KEEL_CHECK_EQ(window.frameCount(), std::uint64_t{1});
    KEEL_CHECK(!scene.needsPaint());

    // The renderer starts failing. The frame is not counted, the scene still needs painting, and the
    // owner is told, with the renderer's own error.
    renderer.failRender = true;
    probe.requestPaint();
    int renders = renderer.renders;
    KEEL_CHECK(!window.renderFrame(false));
    KEEL_CHECK_EQ(renderer.renders, renders + 1);
    KEEL_CHECK_EQ(window.frameCount(), std::uint64_t{1});
    KEEL_CHECK_EQ(window.failedFrameCount(), std::uint64_t{1});
    KEEL_CHECK(scene.needsPaint());
    KEEL_CHECK_EQ(listener.failed, 1);
    KEEL_CHECK(gpu::isDeviceLost(listener.last));

    // Asked again at once, it does not try: nothing is rendered, and nothing is forgotten.
    renders = renderer.renders;
    for (int i = 0; i < 5; ++i) {
        KEEL_CHECK(!window.renderFrame(false));
    }
    KEEL_CHECK_EQ(renderer.renders, renders);
    KEEL_CHECK(scene.needsPaint());

    // It tries again by itself, still fails, and does not tell the owner a second time.
    KEEL_REQUIRE(until([&] { return renderer.renders > renders; }));
    KEEL_CHECK_EQ(listener.failed, 1);
    KEEL_CHECK(window.failedFrameCount() >= std::uint64_t{2});
    KEEL_CHECK(scene.needsPaint());

    // The renderer comes back. The next frame is whole, whatever the scene's damage was, the owner is
    // told once, and the scene is painted.
    renderer.failRender = false;
    KEEL_REQUIRE(until([&] { return window.frameCount() >= 2; }));
    KEEL_CHECK(!renderer.lastWasPartial);
    KEEL_CHECK_EQ(listener.restored, 1);
    KEEL_CHECK_EQ(listener.failed, 1);
    KEEL_CHECK(!scene.needsPaint());
    // And the frame after it is an ordinary one: only what changed.
    probe.requestPaint();
    KEEL_REQUIRE(window.renderFrame(false));
    KEEL_CHECK(renderer.lastWasPartial);

    // A frame that was drawn and could not be shown is a failed frame too, and a new run of them.
    renderer.failPresent = true;
    probe.requestPaint();
    const std::uint64_t frames = window.frameCount();
    KEEL_CHECK(!window.renderFrame(false));
    KEEL_CHECK_EQ(window.frameCount(), frames);
    KEEL_CHECK_EQ(listener.failed, 2);
    KEEL_CHECK(scene.needsPaint());
    renderer.failPresent = false;
    KEEL_REQUIRE(until([&] { return window.frameCount() > frames; }));
    KEEL_CHECK_EQ(listener.restored, 2);

    // So is a target that could not be resized: the size is the window's, the frame is owed.
    renderer.failResize = true;
    const std::uint64_t failedBefore = window.failedFrameCount();
    window.setSize({260.0f, 140.0f});
    KEEL_CHECK(renderer.resizes > 0);
    KEEL_CHECK(window.failedFrameCount() > failedBefore);
    KEEL_CHECK_EQ(listener.failed, 3);
    renderer.failResize = false;
    const std::uint64_t before = window.frameCount();
    KEEL_REQUIRE(until([&] { return window.frameCount() > before; }));
    KEEL_CHECK_EQ(listener.restored, 3);
    KEEL_CHECK(!renderer.lastWasPartial);
}

KEEL_TEST(ui_window_text_typed_with_altgr_arrives_as_text_and_not_as_a_chord) {
    // AltGr as Windows reports it: Control and Alt both down in the thread's key state, which is what
    // the window reads. The character is text, so it arrives with neither; the key-down before it says
    // what is held, and it is the reader of a shortcut that leaves Control-with-Alt alone.
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.scene.layoutIfNeeded();
    rig.scene.setFocus(rig.probe);
    const HWND hwnd = rig.hwnd();
    BYTE saved[256] = {};
    KEEL_REQUIRE(GetKeyboardState(saved) != 0);
    BYTE held[256];
    std::memcpy(held, saved, sizeof(held));
    for (const int vk : {VK_CONTROL, VK_LCONTROL, VK_MENU, VK_RMENU}) {
        held[vk] = 0x80;
    }
    KEEL_REQUIRE(SetKeyboardState(held) != 0);
    SendMessageW(hwnd, WM_KEYDOWN, 'Q', 0);
    const KeyEvent down = rig.probe->keys.empty() ? KeyEvent{} : rig.probe->keys.back();
    SendMessageW(hwnd, WM_CHAR, static_cast<WPARAM>(L'@'), 0);
    const KeyEvent text = rig.probe->keys.empty() ? KeyEvent{} : rig.probe->keys.back();
    static_cast<void>(SetKeyboardState(saved));

    KEEL_CHECK(down.kind == KeyKind::Down && down.key == Key::Q);
    KEEL_CHECK(down.modifiers.control && down.modifiers.alt); // the premise: the state was read
    KEEL_CHECK(text.kind == KeyKind::Text);
    KEEL_CHECK(std::string(text.text) == "@");
    KEEL_CHECK(!text.modifiers.control);
    KEEL_CHECK(!text.modifiers.command);
    KEEL_CHECK(!text.modifiers.alt);
}

KEEL_TEST(ui_window_the_second_press_of_a_middle_or_side_double_click_is_a_press) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.scene.layoutIfNeeded();
    const HWND hwnd = rig.hwnd();
    const LPARAM where = rig.at(12.0f, 8.0f);
    auto presses = [&](PointerButton button) {
        int count = 0;
        for (const PointerEvent& e : rig.probe->events) {
            count += e.kind == PointerKind::Down && e.button == button ? 1 : 0;
        }
        return count;
    };
    SendMessageW(hwnd, WM_MBUTTONDOWN, MK_MBUTTON, where);
    SendMessageW(hwnd, WM_MBUTTONUP, 0, where);
    SendMessageW(hwnd, WM_MBUTTONDBLCLK, MK_MBUTTON, where);
    KEEL_CHECK_EQ(presses(PointerButton::Middle), 2);
    KEEL_CHECK_EQ(rig.probe->events.back().clickCount, 2u);
    KEEL_CHECK(rig.scene.captured() == rig.probe); // so a drag begun on it tracks
    SendMessageW(hwnd, WM_MBUTTONUP, 0, where);
    KEEL_CHECK(rig.scene.captured() == nullptr);

    for (const WORD side : {WORD{XBUTTON1}, WORD{XBUTTON2}}) {
        const PointerButton button = side == XBUTTON1 ? PointerButton::Back : PointerButton::Forward;
        const WORD key = side == XBUTTON1 ? WORD{MK_XBUTTON1} : WORD{MK_XBUTTON2};
        SendMessageW(hwnd, WM_XBUTTONDOWN, MAKEWPARAM(key, side), where);
        SendMessageW(hwnd, WM_XBUTTONUP, MAKEWPARAM(0, side), where);
        SendMessageW(hwnd, WM_XBUTTONDBLCLK, MAKEWPARAM(key, side), where);
        KEEL_CHECK_EQ(presses(button), 2);
        KEEL_CHECK_EQ(rig.probe->events.back().clickCount, 2u);
        SendMessageW(hwnd, WM_XBUTTONUP, MAKEWPARAM(0, side), where);
        KEEL_CHECK(rig.scene.captured() == nullptr);
    }
}

KEEL_TEST(ui_window_a_minimized_window_is_not_a_window_resized_to_nothing) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.scene.layoutIfNeeded();
    const std::uint32_t width = rig.window->pixelWidth();
    const std::uint32_t height = rig.window->pixelHeight();
    const Size laidOut = rig.scene.size();
    KEEL_REQUIRE(width > 1u && height > 1u);
    rig.listener.lastSize = Size{};
    // What Windows sends a top-level window as it is minimized: a size of nothing.
    SendMessageW(rig.hwnd(), WM_SIZE, SIZE_MINIMIZED, 0);
    KEEL_CHECK_EQ(rig.window->pixelWidth(), width);
    KEEL_CHECK_EQ(rig.window->pixelHeight(), height);
    KEEL_CHECK(rig.scene.size() == laidOut);
    KEEL_CHECK(rig.listener.lastSize == Size{}); // nobody was told the editor is one pixel wide
    // A size someone chose is still a size.
    rig.window->setSize({300.0f, 150.0f});
    KEEL_CHECK_NEAR(rig.listener.lastSize.width, 300.0f, 1.0f);
    KEEL_CHECK(rig.window->pixelWidth() > width);
}

namespace {

/// Animates until told to stop, and stops without damaging anything.
class Idler final : public Element {
public:
    Size measure(const BoxConstraints& constraints) override { return constraints.constrain({60.0f, 40.0f}); }
    void paint(Painter& painter) override { painter.fillRect(localBounds(), Color::white()); }
    void tick(double, double) override { requestPaint(); }
};

} // namespace

// The frame timer paces an animation, and it stops when the animation does. Only a paint stopped it,
// and a scene that stops animating without damaging anything is never painted again: the timer then
// woke the host's UI thread some sixty times a second under an editor showing nothing new. The
// window is shown, off-screen, for the reason the test above gives: a hidden window is never painted.
// The bound that can fail is a count of timer messages after the animation has stopped, which only
// grows with time: a loaded machine delivers fewer, never more.
KEEL_TEST(ui_window_the_frame_timer_stops_when_nothing_is_left_to_draw) {
    base::NonRealtime nrt;
    gpu::RendererOptions ro;
    ro.backend = gpu::Backend::Software;
    auto renderer = gpu::Renderer::create(nrt, ro);
    KEEL_REQUIRE(renderer.ok());

    WNDCLASSW hostClass{};
    hostClass.lpfnWndProc = DefWindowProcW;
    hostClass.hInstance = GetModuleHandleW(nullptr);
    hostClass.lpszClassName = L"KeelTestIdleHost";
    static_cast<void>(RegisterClassW(&hostClass));
    const HWND host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"KeelTestIdleHost", L"host",
                                      WS_POPUP | WS_CLIPCHILDREN, -20000, -20000, 240, 160, nullptr, nullptr,
                                      GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(host != nullptr);
    ShowWindow(host, SW_SHOWNOACTIVATE);

    Scene scene;
    Idler& idler = scene.root().emplace<Idler>();
    idler.setAnimating(true);
    platform::WindowOptions options = hiddenOptions();
    options.parent = host;
    options.size = {120.0f, 80.0f};
    options.visible = true;
    options.tickIntervalMs = 1000; // the editor's own tick is a timer too; it is not the one counted
    options.vsync = false;
    auto created = platform::Window::create(nrt, options, scene, *renderer.value());
    KEEL_REQUIRE(created.ok());
    platform::Window& window = *created.value();
    const HWND hwnd = static_cast<HWND>(window.nativeHandle());
    constexpr WPARAM kFrameTimerId = 2; // win32_window.cpp's kFrameTimer

    int frameTimers = 0;
    auto pumpFor = [&](double seconds, const std::uint64_t* untilFrames) {
        const double start = platform::now();
        MSG msg;
        while (platform::now() - start < seconds && (untilFrames == nullptr || window.frameCount() < *untilFrames)) {
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.hwnd == hwnd && msg.message == WM_TIMER && msg.wParam == kFrameTimerId) {
                    ++frameTimers;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            Sleep(1);
        }
    };

    // Animating: frames come, paced by the timer. Sixty seconds is a bound no scheduler delay reaches;
    // the wait ends at the third frame.
    InvalidateRect(hwnd, nullptr, FALSE);
    const std::uint64_t wanted = window.frameCount() + 3;
    pumpFor(60.0, &wanted);
    KEEL_REQUIRE(window.frameCount() >= wanted);
    KEEL_CHECK(frameTimers >= 1); // the premise: the timer was running

    // It stops, and damages nothing. The timer fires at most once more and finds nothing to do.
    idler.setAnimating(false);
    KEEL_CHECK(!scene.animating());
    frameTimers = 0;
    const std::uint64_t framesBefore = window.frameCount();
    pumpFor(0.5, nullptr);
    std::printf("    in 0.5 s after the animation stopped: %d frame-timer messages, %llu frames\n", frameTimers,
                static_cast<unsigned long long>(window.frameCount() - framesBefore));
    KEEL_CHECK(frameTimers <= 2);

    // And it starts again when there is something to draw.
    idler.setAnimating(true);
    const std::uint64_t again = window.frameCount() + 3;
    pumpFor(60.0, &again);
    KEEL_CHECK(window.frameCount() >= again);
    window.close();
    DestroyWindow(host);
}

// Shift turns a wheel sideways, and the wheel reads it from its message's own key flags. A posted
// wheel - what a test or an automation tool sends - carries its keys there and nowhere else: the
// thread's key state is only what the keyboard last said. Found by Spectral Scrambler posting wheels
// to the standalone app (KEEL_AUDIT.md 2.8). Real input carries the same keys in both places.
KEEL_TEST(ui_window_a_wheel_reads_shift_and_ctrl_from_its_own_key_flags) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.scene.layoutIfNeeded();
    const HWND hwnd = rig.hwnd();
    // Over the probe, in the screen coordinates a wheel message carries.
    POINT screen{static_cast<LONG>(10.0f * rig.window->scale()), static_cast<LONG>(10.0f * rig.window->scale())};
    KEEL_REQUIRE(ClientToScreen(hwnd, &screen) != FALSE);
    const LPARAM where = MAKELPARAM(screen.x, screen.y);
    const auto lastWheel = [&rig]() -> const PointerEvent* {
        for (auto it = rig.probe->events.rbegin(); it != rig.probe->events.rend(); ++it) {
            if (it->kind == PointerKind::Wheel) {
                return &*it;
            }
        }
        return nullptr;
    };

    // Sent with Shift in its flags, and Shift not held on the keyboard.
    rig.probe->events.clear();
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT, WHEEL_DELTA), where);
    const PointerEvent* wheel = lastWheel();
    KEEL_REQUIRE(wheel != nullptr);
    KEEL_CHECK(wheel->modifiers.shift);
    KEEL_CHECK_FALSE(wheel->modifiers.control);
    KEEL_CHECK_NEAR(wheel->wheelY, 1.0f, 1e-6f);
    // Posted, and taken off the queue the way a real one is.
    rig.probe->events.clear();
    KEEL_REQUIRE(PostMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(MK_SHIFT, static_cast<WORD>(-WHEEL_DELTA)), where) != FALSE);
    MSG msg;
    while (PeekMessageW(&msg, hwnd, WM_MOUSEWHEEL, WM_MOUSEWHEEL, PM_REMOVE) != FALSE) {
        DispatchMessageW(&msg);
    }
    wheel = lastWheel();
    KEEL_REQUIRE(wheel != nullptr);
    KEEL_CHECK(wheel->modifiers.shift);
    KEEL_CHECK_NEAR(wheel->wheelY, -1.0f, 1e-6f);
    // Ctrl the same way, on the sideways wheel.
    rig.probe->events.clear();
    SendMessageW(hwnd, WM_MOUSEHWHEEL, MAKEWPARAM(MK_CONTROL, WHEEL_DELTA), where);
    wheel = lastWheel();
    KEEL_REQUIRE(wheel != nullptr);
    KEEL_CHECK(wheel->modifiers.control && wheel->modifiers.command);
    KEEL_CHECK_FALSE(wheel->modifiers.shift);
    KEEL_CHECK_NEAR(wheel->wheelX, 1.0f, 1e-6f);
    // No flags, no Shift, whatever the keyboard is doing meanwhile.
    rig.probe->events.clear();
    SendMessageW(hwnd, WM_MOUSEWHEEL, MAKEWPARAM(0, WHEEL_DELTA), where);
    wheel = lastWheel();
    KEEL_REQUIRE(wheel != nullptr);
    KEEL_CHECK_FALSE(wheel->modifiers.shift);
}

KEEL_TEST(ui_window_clipboard_round_trip) {
    // The system clipboard is shared with the user: only on request, and the text is put back.
    if (std::getenv("KEEL_TEST_CLIPBOARD") == nullptr) {
        KEEL_SKIP("set KEEL_TEST_CLIPBOARD=1 to exercise the system clipboard");
    }
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    std::string previous;
    const bool hadText = rig.window->readClipboardText(previous) && !previous.empty();
    const std::string sample = "keel \xe2\x9c\x93 clipboard";
    rig.scene.setClipboardText(sample);
    KEEL_CHECK(rig.scene.clipboardText() == sample);
    std::string direct;
    KEEL_CHECK(rig.window->readClipboardText(direct));
    KEEL_CHECK(direct == sample);
    if (hadText) {
        static_cast<void>(rig.window->writeClipboardText(previous));
    }
}

KEEL_TEST(ui_window_takes_files_dragged_onto_it) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    // The test process has no apartment of its own, so the window made one and both services are
    // there. A host that already chose a multi-threaded apartment would get neither, and say so.
    KEEL_CHECK(rig.window->acceptsFileDrops());
    KEEL_CHECK(rig.scene.fileDialogsAvailable());

    // A window that asks for no drops registers none.
    platform::WindowOptions quiet = hiddenOptions();
    quiet.acceptFileDrops = false;
    Rig without(quiet);
    KEEL_REQUIRE(without.window != nullptr);
    KEEL_CHECK_FALSE(without.window->acceptsFileDrops());
    KEEL_CHECK(without.scene.fileDialogsAvailable()); // the dialogs are the other capability

    // The module's drop target, driven with a data object of the test's own: this is the OLE half
    // the desktop would drive, translated into what the window reports to its scene.
    RecordingSink sink;
    IDropTarget* target = platform::detail::registerFileDrops(without.hwnd(), sink);
    KEEL_REQUIRE(target != nullptr);
    auto* files = new FileList({L"C:\\packs\\Bell.keelpreset", L"C:\\packs\\Pad.wav"});
    POINT origin{0, 0};
    ClientToScreen(without.hwnd(), &origin);
    POINTL at{origin.x + 12, origin.y + 8};
    DWORD effect = DROPEFFECT_COPY | DROPEFFECT_MOVE;

    KEEL_CHECK(target->DragEnter(files, MK_LBUTTON, at, &effect) == S_OK);
    KEEL_CHECK_EQ(effect, static_cast<DWORD>(DROPEFFECT_COPY)); // the sink took it
    KEEL_REQUIRE_EQ(sink.kinds.size(), std::size_t{1});
    KEEL_CHECK(sink.kinds[0] == DropKind::Over);
    KEEL_REQUIRE_EQ(sink.last.size(), std::size_t{2});
    KEEL_CHECK(sink.last[0] == "C:\\packs\\Bell.keelpreset");
    KEEL_CHECK(sink.last[1] == "C:\\packs\\Pad.wav");
    KEEL_CHECK_EQ(sink.points[0].x, at.x); // screen pixels, as the drag reports them

    // A move keeps the paths the entry read; refusing reports no effect back to the desktop.
    sink.take = false;
    at.x += 4;
    effect = DROPEFFECT_COPY;
    KEEL_CHECK(target->DragOver(MK_LBUTTON, at, &effect) == S_OK);
    KEEL_CHECK_EQ(effect, static_cast<DWORD>(DROPEFFECT_NONE));
    KEEL_REQUIRE_EQ(sink.kinds.size(), std::size_t{2});
    KEEL_CHECK(sink.kinds[1] == DropKind::Over);
    KEEL_CHECK_EQ(sink.last.size(), std::size_t{2});

    // Leaving reports it once; a second leave has nothing to report.
    KEEL_CHECK(target->DragLeave() == S_OK);
    KEEL_REQUIRE_EQ(sink.kinds.size(), std::size_t{3});
    KEEL_CHECK(sink.kinds[2] == DropKind::Leave);
    KEEL_CHECK(target->DragLeave() == S_OK);
    KEEL_CHECK_EQ(sink.kinds.size(), std::size_t{3});

    // A drop that arrives without a move first still carries its files.
    sink.take = true;
    effect = DROPEFFECT_COPY;
    KEEL_CHECK(target->Drop(files, MK_LBUTTON, at, &effect) == S_OK);
    KEEL_CHECK_EQ(effect, static_cast<DWORD>(DROPEFFECT_COPY));
    KEEL_REQUIRE_EQ(sink.kinds.size(), std::size_t{4});
    KEEL_CHECK(sink.kinds[3] == DropKind::Drop);
    KEEL_CHECK_EQ(sink.last.size(), std::size_t{2});

    // A drag carrying no files at all is refused without reaching the scene.
    auto* empty = new FileList({});
    effect = DROPEFFECT_COPY;
    KEEL_CHECK(empty->QueryGetData(nullptr) == DV_E_FORMATETC);
    KEEL_CHECK(target->DragEnter(empty, 0, at, &effect) == S_OK);
    KEEL_CHECK_EQ(effect, static_cast<DWORD>(DROPEFFECT_NONE));
    KEEL_CHECK_EQ(sink.kinds.size(), std::size_t{4});

    platform::detail::revokeFileDrops(without.hwnd(), target);
    files->Release();
    empty->Release();
}

// Dragging files out (Bad Memory's render into Live, 2026-09-23). The half this machine can run: the
// data object the drag carries, read back by Keel's own drop target as the paths it was given, and
// the source's decisions. Whether another program - Live above all - accepts the drag needs a person
// with a mouse, and is recorded as NOT VERIFIED in docs/UI_DESIGN.md §10.
KEEL_TEST(ui_window_drags_files_out_as_a_list_the_drop_side_reads) {
    TempFile bell(L"Bell.wav");
    TempFile cafe(L"Café Noir.wav");
    KEEL_REQUIRE(bell.made && cafe.made);
    const std::vector<std::string> paths{bell.utf8(), cafe.utf8()};

    IDataObject* data = platform::detail::createFileDataObject(paths);
    KEEL_REQUIRE(data != nullptr);
    FORMATETC files{};
    files.cfFormat = CF_HDROP;
    files.dwAspect = DVASPECT_CONTENT;
    files.lindex = -1;
    files.tymed = TYMED_HGLOBAL;
    KEEL_CHECK(data->QueryGetData(&files) == S_OK);
    FORMATETC text = files;
    text.cfFormat = CF_UNICODETEXT;
    KEEL_CHECK(data->QueryGetData(&text) == DV_E_FORMATETC);
    // What a target that lists the formats first is told: the file list, once.
    IEnumFORMATETC* formats = nullptr;
    KEEL_REQUIRE(data->EnumFormatEtc(DATADIR_GET, &formats) == S_OK && formats != nullptr);
    FORMATETC listed[4] = {};
    ULONG count = 0;
    static_cast<void>(formats->Next(4, listed, &count));
    formats->Release();
    KEEL_REQUIRE_EQ(count, ULONG{1});
    KEEL_CHECK_EQ(listed[0].cfFormat, static_cast<CLIPFORMAT>(CF_HDROP));

    platform::WindowOptions quiet = hiddenOptions();
    quiet.acceptFileDrops = false; // the test registers the module's target itself
    Rig rig(quiet);
    KEEL_REQUIRE(rig.window != nullptr);
    RecordingSink sink;
    IDropTarget* target = platform::detail::registerFileDrops(rig.hwnd(), sink);
    KEEL_REQUIRE(target != nullptr);
    POINT origin{0, 0};
    ClientToScreen(rig.hwnd(), &origin);
    POINTL at{origin.x + 5, origin.y + 5};
    DWORD effect = DROPEFFECT_COPY;
    KEEL_CHECK(target->DragEnter(data, MK_LBUTTON, at, &effect) == S_OK);
    std::printf("  read back %zu of %zu paths, the second %s\n", sink.last.size(), paths.size(),
                sink.last.size() == 2 && sink.last[1] == paths[1] ? "byte for byte, accent included" : "DIFFERENT");
    KEEL_CHECK(sink.last == paths);
    effect = DROPEFFECT_COPY;
    KEEL_CHECK(target->Drop(data, 0, at, &effect) == S_OK);
    KEEL_CHECK_EQ(effect, static_cast<DWORD>(DROPEFFECT_COPY));
    KEEL_CHECK(sink.last == paths);
    platform::detail::revokeFileDrops(rig.hwnd(), target);
    data->Release();

    // The source ends the drag on Escape, drops when the button is let go, and goes on while held.
    IDropSource* source = platform::detail::createFileDropSource();
    KEEL_REQUIRE(source != nullptr);
    KEEL_CHECK(source->QueryContinueDrag(TRUE, MK_LBUTTON) == DRAGDROP_S_CANCEL);
    KEEL_CHECK(source->QueryContinueDrag(FALSE, MK_LBUTTON) == S_OK);
    KEEL_CHECK(source->QueryContinueDrag(FALSE, MK_RBUTTON) == S_OK);
    KEEL_CHECK(source->QueryContinueDrag(FALSE, 0) == DRAGDROP_S_DROP);
    KEEL_CHECK(source->GiveFeedback(DROPEFFECT_COPY) == DRAGDROP_S_USEDEFAULTCURSORS);
    source->Release();
}

// The drag starts on a later turn of the loop, and only while the press that asked is still going on:
// a posted message is handed out before input, so a quick flick can have let go with its release
// still queued, and a drag started then would drop at once wherever the pointer was. Whether it
// starts or not, the press is over before the end is reported, so the release is no click. The
// platform's drag is a stand-in throughout: a regression here can never start a real one.
KEEL_TEST(ui_window_a_file_drag_waits_for_the_loop_and_starts_only_while_the_press_goes_on) {
    TempFile render(L"Dream.wav");
    KEEL_REQUIRE(render.made);
    const std::vector<std::string> file{render.utf8()};
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    KEEL_CHECK(rig.scene.fileDragsAvailable());
    rig.scene.layoutIfNeeded();
    const HWND hwnd = rig.hwnd();
    std::vector<FileDragOutcome> ends;
    const auto pump = [&ends](std::size_t until) {
        for (int i = 0; i < 50 && ends.size() < until; ++i) {
            static_cast<void>(platform::pumpMessages(false));
        }
    };
    const auto press = [&] {
        SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, rig.at(12.0f, 8.0f));
        return rig.scene.captured() == rig.probe;
    };

    {
        // The button is up by the time the request runs: no drag, and the press is cancelled
        // before the report, so the release that follows finds nothing pressed.
        const DragStandIns standIns(false);
        KEEL_REQUIRE(press());
        KEEL_CHECK_FALSE(rig.scene.dragFiles(*rig.probe, {render.utf8() + ".missing"})); // names nothing
        const int cancelsBefore = cancelsHeard(*rig.probe);
        KEEL_CHECK(rig.scene.dragFiles(*rig.probe, file, [&](FileDragOutcome o) {
            ends.push_back(o);
            KEEL_CHECK(rig.scene.captured() == nullptr); // the press is over when this runs
        }));
        KEEL_CHECK(ends.empty()); // it waits for a turn of the loop of its own
        pump(1);
        KEEL_REQUIRE_EQ(ends.size(), std::size_t{1});
        KEEL_CHECK(ends[0] == FileDragOutcome::Cancelled);
        KEEL_CHECK_EQ(DragStandIns::started, 0);
        KEEL_CHECK_EQ(cancelsHeard(*rig.probe) - cancelsBefore, 1);
        KEEL_CHECK_EQ(rig.scene.pendingFileDrags(), std::size_t{0});
        SendMessageW(hwnd, WM_LBUTTONUP, 0, rig.at(12.0f, 8.0f));
        KEEL_CHECK_FALSE(rig.probe->pressed());
    }
    {
        // The button reads as held, but the release is already queued behind the request: the press
        // that asked is over, and a new one must not carry its files.
        const DragStandIns standIns(true);
        KEEL_REQUIRE(press());
        KEEL_CHECK(rig.scene.dragFiles(*rig.probe, file, [&](FileDragOutcome o) { ends.push_back(o); }));
        PostMessageW(hwnd, WM_LBUTTONUP, 0, rig.at(12.0f, 8.0f));
        pump(2);
        KEEL_REQUIRE_EQ(ends.size(), std::size_t{2});
        KEEL_CHECK(ends[1] == FileDragOutcome::Cancelled);
        KEEL_CHECK_EQ(DragStandIns::started, 0);
    }
    {
        // Held, nothing queued: the drag starts with the files it was asked for, and what the
        // platform reports is what the element hears. Its press is over by then too.
        const DragStandIns standIns(true);
        DragStandIns::takes = true;
        KEEL_REQUIRE(press());
        const int cancelsBefore = cancelsHeard(*rig.probe);
        KEEL_CHECK(rig.scene.dragFiles(*rig.probe, file, [&](FileDragOutcome o) { ends.push_back(o); }));
        pump(3);
        std::printf("  started %d drag(s), carrying %zu file(s); the element heard %d cancel(s)\n", DragStandIns::started,
                    DragStandIns::paths.size(), cancelsHeard(*rig.probe) - cancelsBefore);
        KEEL_REQUIRE_EQ(ends.size(), std::size_t{3});
        KEEL_CHECK(ends[2] == FileDragOutcome::Dropped);
        KEEL_CHECK_EQ(DragStandIns::started, 1);
        KEEL_CHECK(DragStandIns::paths == file);
        KEEL_CHECK(rig.scene.captured() == nullptr);
        KEEL_CHECK(cancelsHeard(*rig.probe) - cancelsBefore >= 1);
    }
    {
        // A drag asked for and not yet started when the window closes is dropped without a report.
        const DragStandIns standIns(true);
        KEEL_REQUIRE(press());
        int late = 0;
        KEEL_CHECK(rig.scene.dragFiles(*rig.probe, file, [&](FileDragOutcome) { ++late; }));
        rig.window->close();
        for (int i = 0; i < 10; ++i) {
            static_cast<void>(platform::pumpMessages(false));
        }
        KEEL_CHECK_EQ(late, 0);
        KEEL_CHECK_EQ(DragStandIns::started, 0);
        KEEL_CHECK_EQ(rig.scene.pendingFileDrags(), std::size_t{0});
        KEEL_CHECK_FALSE(rig.scene.fileDragsAvailable());
    }
}

KEEL_TEST(ui_window_file_dialog_requests_wait_for_the_message_loop) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    KEEL_CHECK(rig.scene.fileDialogsAvailable());

    FileDialogRequest request;
    request.kind = FileDialogKind::OpenFile;
    request.title = "Import preset";
    int answers = 0;
    // The request is taken and queued; the dialog itself would open on the next turn of the loop,
    // which this test never runs, so nothing modal ever appears.
    KEEL_CHECK(rig.scene.chooseFiles(request, [&](const FileDialogResult&) { ++answers; }));
    KEEL_CHECK_EQ(answers, 0);
    KEEL_CHECK_EQ(rig.scene.pendingFileDialogs(), std::size_t{1});

    // Closing the window drops what was never answered, without calling back.
    rig.window->close();
    KEEL_CHECK_FALSE(rig.window->isOpen());
    KEEL_CHECK_EQ(answers, 0);
    KEEL_CHECK_FALSE(rig.scene.fileDialogsAvailable()); // the window let its apartment go
}

KEEL_TEST(ui_window_file_dialog_opens) {
    // Modal and waiting for a person: only on request.
    if (std::getenv("KEEL_TEST_FILE_DIALOG") == nullptr) {
        KEEL_SKIP("set KEEL_TEST_FILE_DIALOG=1 to open a real file dialog");
    }
    platform::WindowOptions options = hiddenOptions();
    options.visible = true;
    Rig rig(options);
    KEEL_REQUIRE(rig.window != nullptr);
    FileDialogRequest request;
    request.kind = FileDialogKind::OpenFile;
    request.title = "Pick any file, or cancel";
    request.filters.push_back(FileFilter{"Every file", {}});
    bool answered = false;
    FileDialogResult got;
    KEEL_CHECK(rig.scene.chooseFiles(request, [&](const FileDialogResult& r) {
        answered = true;
        got = r;
    }));
    while (!answered && rig.window->isOpen()) {
        static_cast<void>(platform::pumpMessages(true));
    }
    KEEL_CHECK(answered);
    std::printf("  (chose %s)\n", got.cancelled() ? "nothing" : got.path().c_str());
}

KEEL_TEST(ui_window_partial_presents_keep_the_frame_whole) {
    // A whole frame, then two partial presents of different rectangles. The back buffer afterwards
    // is the buffer the second frame went into: DXGI must have carried everything outside its
    // dirty rectangle over from the first frame, so the probe and the background are both there.
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.renderer != nullptr);
    KEEL_REQUIRE(rig.window != nullptr);
    KEEL_REQUIRE(rig.window->renderTarget() != nullptr);
    KEEL_CHECK(rig.window->renderFrame(true));
    KEEL_CHECK_FALSE(rig.window->lastFrameStats().partial);
    rig.probe->requestPaint({0.0f, 0.0f, 10.0f, 10.0f});
    KEEL_CHECK(rig.window->renderFrame(false));
    KEEL_CHECK(rig.window->lastFrameStats().partial);
    rig.probe->requestPaint({30.0f, 20.0f, 10.0f, 10.0f});
    KEEL_CHECK(rig.window->renderFrame(false));
    KEEL_CHECK(rig.window->lastFrameStats().partial);
    rig.renderer->finish();
    auto pixels = rig.renderer->readback(*rig.window->renderTarget());
    KEEL_REQUIRE(pixels.ok());
    const image::Image& img = pixels.value();
    const float s = rig.window->scale();
    const auto at = [&](float x, float y) { return img.pixel(static_cast<std::uint32_t>(x * s), static_cast<std::uint32_t>(y * s)); };
    const std::uint8_t* inProbe = at(5.0f, 5.0f);       // inside the first dirty rectangle
    const std::uint8_t* probeFar = at(55.0f, 35.0f);    // the probe, outside both dirty rectangles
    const std::uint8_t* background = at(150.0f, 100.0f); // the theme background, outside everything
    const Color bg = rig.scene.theme().color(theme::kColorBackground);
    KEEL_CHECK(inProbe[0] == 255 && inProbe[1] == 255 && inProbe[2] == 255);
    KEEL_CHECK(probeFar[0] == 255 && probeFar[1] == 255 && probeFar[2] == 255);
    KEEL_CHECK(std::abs(static_cast<int>(background[0]) - static_cast<int>(bg.r * 255.0f + 0.5f)) <= 1);
    KEEL_CHECK(std::abs(static_cast<int>(background[2]) - static_cast<int>(bg.b * 255.0f + 0.5f)) <= 1);
    KEEL_CHECK_EQ(static_cast<int>(background[3]), 255);
}

namespace {

struct Rgba {
    std::uint8_t r = 0;
    std::uint8_t g = 0;
    std::uint8_t b = 0;
};

/// An 8 x 4 picture in four 4 x 2 quadrants: top left, top right, bottom left, bottom right.
image::Image quadrants(Rgba tl, Rgba tr, Rgba bl, Rgba br) {
    image::Image img(8, 4, image::PixelFormat::Rgba8);
    for (std::uint32_t y = 0; y < 4; ++y) {
        for (std::uint32_t x = 0; x < 8; ++x) {
            const Rgba c = y < 2 ? (x < 4 ? tl : tr) : (x < 4 ? bl : br);
            std::uint8_t* p = img.pixel(x, y);
            p[0] = c.r;
            p[1] = c.g;
            p[2] = c.b;
            p[3] = 255;
        }
    }
    return img;
}

/// What an editor's spectrogram panel is, reduced: its picture drawn four times as large, 32 x 16
/// dips at the scene's origin.
class PicturePanel final : public Element {
public:
    Size measure(const BoxConstraints& constraints) override { return constraints.constrain({32.0f, 16.0f}); }
    void paint(Painter& painter) override { painter.drawImage(image, {0.0f, 0.0f, 32.0f, 16.0f}, {0.0f, 0.0f, 8.0f, 4.0f}); }
    ImageId image = kNoImage;
};

/// Checks what the window's last frame drew, each quadrant around its middle, where the filter only
/// ever blends a quadrant's own colour, at whatever scale the monitor gives the window. A window's
/// swap chain has two buffers and a present moves rendering on to the other one, so the buffer a
/// readback sees after a present holds the frame before: one more whole frame is presented first,
/// and the frame under test is read back from its own buffer (as the partial-present test above
/// reads its second frame).
bool windowShows(gpu::Renderer& renderer, platform::Window& window, Rgba tl, Rgba tr, Rgba bl, Rgba br) {
    if (!window.renderFrame(true)) {
        std::printf("    the window drew no frame to move past the one under test\n");
        return false;
    }
    renderer.finish();
    auto pixels = renderer.readback(*window.renderTarget());
    if (!pixels.ok()) {
        std::printf("    no readback of the window\n");
        return false;
    }
    const float s = window.scale();
    bool ok = true;
    const struct {
        float x;
        float y;
        Rgba want;
        const char* name;
    } quadrant[] = {{8.0f, 4.0f, tl, "top left"}, {24.0f, 4.0f, tr, "top right"}, {8.0f, 12.0f, bl, "bottom left"},
                    {24.0f, 12.0f, br, "bottom right"}};
    for (const auto& q : quadrant) {
        for (const float dx : {-2.0f, 0.0f, 2.0f}) {
            for (const float dy : {-1.0f, 0.0f, 1.0f}) {
                const auto x = static_cast<std::uint32_t>((q.x + dx) * s);
                const auto y = static_cast<std::uint32_t>((q.y + dy) * s);
                const std::uint8_t* p = pixels.value().pixel(x, y);
                if (p[0] != q.want.r || p[1] != q.want.g || p[2] != q.want.b || p[3] != 255) {
                    std::printf("    %s quadrant at device (%u, %u), scale %.2f: %u %u %u %u, expected %u %u %u 255\n", q.name, x,
                                y, static_cast<double>(s), p[0], p[1], p[2], p[3], q.want.r, q.want.g, q.want.b);
                    ok = false;
                }
            }
        }
    }
    return ok;
}

std::unique_ptr<gpu::Renderer> softwareRenderer(const base::NonRealtime& nrt) {
    gpu::RendererOptions ro;
    ro.backend = gpu::Backend::Software;
    auto created = gpu::Renderer::create(nrt, ro);
    return created.ok() ? std::move(created.value()) : nullptr;
}

} // namespace

// An editor outlives its windows: a plug-in's window is destroyed when the host closes it, with the
// renderer that drew it, and made again for the same editor. Its pictures must come back with it,
// drawn by the new renderer from the scene's store, with nothing done by the product.
KEEL_TEST(ui_window_a_window_made_again_for_the_same_scene_draws_its_image) {
    base::NonRealtime nrt;
    const Rgba red{255, 0, 0};
    const Rgba green{0, 255, 0};
    const Rgba blue{0, 0, 255};
    const Rgba yellow{255, 255, 0};
    Scene scene;
    PicturePanel& panel = scene.root().emplace<PicturePanel>();
    auto created = scene.images().create(quadrants(red, green, blue, yellow));
    KEEL_REQUIRE(created.ok());
    panel.image = created.value();
    const auto open = [&](gpu::Renderer& renderer) -> std::unique_ptr<platform::Window> {
        platform::WindowOptions options = hiddenOptions();
        options.vsync = false; // a locked session holds each vsync present about 100 ms
        auto made = platform::Window::create(nrt, options, scene, renderer);
        return made.ok() ? std::move(made.value()) : nullptr;
    };
    {
        auto renderer = softwareRenderer(nrt);
        KEEL_REQUIRE(renderer != nullptr);
        auto window = open(*renderer);
        KEEL_REQUIRE(window != nullptr);
        KEEL_CHECK(window->renderFrame(true));
        KEEL_CHECK_EQ(window->lastFrameStats().imagesUploaded, 1u);
        KEEL_CHECK(windowShows(*renderer, *window, red, green, blue, yellow));
    } // closed: the window, then its renderer and the atlas that held the picture

    // Opened again, as a host does: a new renderer and a new window for the same scene.
    auto renderer = softwareRenderer(nrt);
    KEEL_REQUIRE(renderer != nullptr);
    {
        auto window = open(*renderer);
        KEEL_REQUIRE(window != nullptr);
        KEEL_CHECK(window->renderFrame(true));
        KEEL_CHECK_EQ(window->lastFrameStats().imagesUploaded, 1u); // from the store's copy
        KEEL_CHECK(windowShows(*renderer, *window, red, green, blue, yellow));
    }
    // And again on that renderer, as a host that detaches and re-attaches a view does: its atlas still
    // holds the picture, so nothing is uploaded.
    auto window = open(*renderer);
    KEEL_REQUIRE(window != nullptr);
    KEEL_CHECK(window->renderFrame(true));
    KEEL_CHECK_EQ(window->lastFrameStats().imagesUploaded, 0u);
    KEEL_CHECK(windowShows(*renderer, *window, red, green, blue, yellow));

    // The product refills its picture while the window is open: the window draws the panel again,
    // and only the panel.
    const Rgba magenta{255, 0, 255};
    const Rgba cyan{0, 255, 255};
    const Rgba white{255, 255, 255};
    const Rgba gray{128, 128, 128};
    KEEL_REQUIRE(scene.images().update(panel.image, quadrants(magenta, cyan, white, gray)).ok());
    KEEL_CHECK(scene.needsPaint());
    KEEL_CHECK(window->renderFrame(false));
    KEEL_CHECK(window->lastFrameStats().partial);
    KEEL_CHECK_EQ(window->lastFrameStats().imagesUploaded, 1u);
    KEEL_CHECK(windowShows(*renderer, *window, magenta, cyan, white, gray));
}

KEEL_TEST(ui_window_resizes_and_closes) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.window->setSize({300.0f, 150.0f});
    KEEL_CHECK_NEAR(rig.window->size().width, 300.0f, 1.0f);
    KEEL_CHECK_NEAR(rig.scene.size().height, 150.0f, 1.0f);
    KEEL_CHECK_NEAR(rig.listener.lastSize.width, 300.0f, 1.0f);
    KEEL_CHECK(rig.window->renderFrame(true));
    // The listener can veto a close request.
    rig.listener.allowClose = false;
    SendMessageW(rig.hwnd(), WM_CLOSE, 0, 0);
    KEEL_CHECK_EQ(rig.listener.closeRequests, 1);
    KEEL_CHECK(rig.window->isOpen());
    rig.listener.allowClose = true;
    SendMessageW(rig.hwnd(), WM_CLOSE, 0, 0);
    KEEL_CHECK(!rig.window->isOpen());
    KEEL_CHECK(rig.window->nativeHandle() == nullptr);
    KEEL_CHECK(!rig.window->renderFrame(true));
    KEEL_CHECK(platform::pumpMessages(false));
}

KEEL_TEST(ui_window_embeds_in_a_parent) {
    Rig parentRig(hiddenOptions());
    KEEL_REQUIRE(parentRig.window != nullptr);
    platform::WindowOptions child = hiddenOptions();
    child.parent = parentRig.window->nativeHandle();
    child.size = {120.0f, 80.0f};
    child.visible = true;
    Scene childScene;
    Probe& probe = childScene.root().emplace<Probe>();
    auto created = platform::Window::create(parentRig.nrt, child, childScene, *parentRig.renderer);
    KEEL_REQUIRE(created.ok());
    platform::Window& window = *created.value();
    const HWND hwnd = static_cast<HWND>(window.nativeHandle());
    KEEL_CHECK((GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CHILD) != 0);
    KEEL_CHECK(GetParent(hwnd) == parentRig.hwnd());
    KEEL_CHECK_NEAR(window.size().width, 120.0f, 1.0f);
    KEEL_CHECK(window.renderFrame(true));
    SendMessageW(hwnd, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(5, 5));
    KEEL_CHECK(!probe.events.empty());
    window.close();
    KEEL_CHECK(!window.isOpen());
    KEEL_CHECK(parentRig.window->isOpen());
    KEEL_CHECK(platform::now() > 0.0);
}

// A top-level window's own menu carries its owner's commands - the standalone's settings - and the
// owner sees every key before the scene does, so a shortcut of its own works whatever has the focus.
KEEL_TEST(ui_window_carries_menu_commands_and_offers_keys_to_its_owner_first) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    const HWND hwnd = rig.hwnd();
    HMENU menu = GetSystemMenu(hwnd, FALSE);
    KEEL_REQUIRE(menu != nullptr);
    const int before = GetMenuItemCount(menu);
    KEEL_CHECK(rig.window->addMenuCommand(0, "Settings\tCtrl+,"));
    KEEL_CHECK(rig.window->addMenuCommand(3, "Input \xC3\xA9")); // UTF-8 in, the wide menu out
    KEEL_CHECK_FALSE(rig.window->addMenuCommand(platform::Window::kMaxMenuCommands, "Too far"));
    KEEL_REQUIRE_EQ(GetMenuItemCount(menu), before + 3); // a separator, then the two
    wchar_t text[64] = {};
    GetMenuStringW(menu, static_cast<UINT>(before + 1), text, 64, MF_BYPOSITION);
    KEEL_CHECK(std::wstring(text) == L"Settings\tCtrl+,");
    GetMenuStringW(menu, static_cast<UINT>(before + 2), text, 64, MF_BYPOSITION);
    KEEL_CHECK(std::wstring(text) == L"Input é");
    const UINT settingsId = GetMenuItemID(menu, before + 1);
    const UINT inputId = GetMenuItemID(menu, before + 2);
    KEEL_CHECK_EQ(settingsId & 0xFu, 0u); // WM_SYSCOMMAND keeps the low four bits for the system
    KEEL_CHECK(settingsId < 0xF000u);     // and the ids from SC_SIZE up for its own commands

    SendMessageW(hwnd, WM_SYSCOMMAND, settingsId, 0);
    SendMessageW(hwnd, WM_SYSCOMMAND, inputId | 0x3u, 0); // the low bits the system may set are ignored
    KEEL_CHECK(rig.listener.commands == (std::vector<std::uint32_t>{0, 3}));
    rig.window->setMenuCommandChecked(3, true);
    KEEL_CHECK((GetMenuState(menu, inputId, MF_BYCOMMAND) & MF_CHECKED) != 0);
    rig.window->setMenuCommandChecked(3, false);
    KEEL_CHECK((GetMenuState(menu, inputId, MF_BYCOMMAND) & MF_CHECKED) == 0);

    // Keys: the owner first, and what it takes never reaches the scene.
    rig.scene.setFocus(rig.probe);
    rig.listener.takeKeys = true;
    SendMessageW(hwnd, WM_KEYDOWN, 'K', 0);
    SendMessageW(hwnd, WM_CHAR, static_cast<WPARAM>(L'k'), 0);
    KEEL_CHECK_EQ(rig.listener.keys, 2);
    KEEL_CHECK(rig.probe->keys.empty());
    rig.listener.takeKeys = false;
    SendMessageW(hwnd, WM_KEYDOWN, 'K', 0);
    KEEL_CHECK_EQ(rig.listener.keys, 3);
    KEEL_CHECK_EQ(rig.probe->keys.size(), std::size_t{1});

    // An embedded editor's window has no menu of its own: its host's window does.
    platform::WindowOptions child = hiddenOptions();
    child.parent = rig.window->nativeHandle();
    Scene childScene;
    auto embedded = platform::Window::create(rig.nrt, child, childScene, *rig.renderer);
    KEEL_REQUIRE(embedded.ok());
    KEEL_CHECK_FALSE(embedded.value()->addMenuCommand(0, "Settings"));
}

KEEL_TEST(ui_window_takes_sizes_in_device_pixels) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    rig.window->setPixelSize(333u, 222u);
    KEEL_CHECK_EQ(rig.window->pixelWidth(), 333u);
    KEEL_CHECK_EQ(rig.window->pixelHeight(), 222u);
    const float dpi = rig.window->dpiScale();
    KEEL_CHECK_NEAR(rig.window->size().width, 333.0f / dpi, 1e-3f);
    KEEL_CHECK_NEAR(rig.scene.size().height, 222.0f / dpi, 1e-3f);
    KEEL_CHECK_NEAR(rig.listener.lastSize.width, 333.0f / dpi, 1e-3f);
    KEEL_CHECK_EQ(rig.window->zoom(), 1.0f);
    KEEL_CHECK_EQ(rig.window->scale(), dpi);
}

KEEL_TEST(ui_window_zooms_a_content_size) {
    platform::WindowOptions options = hiddenOptions();
    options.size = {200.0f, 120.0f};
    options.contentSize = {100.0f, 60.0f};
    Rig rig(options);
    KEEL_REQUIRE(rig.window != nullptr);
    const float dpi = rig.window->dpiScale();
    // Twice the content size fills the client area: the scene keeps the content size and is drawn at
    // twice the monitor's scale.
    KEEL_CHECK_NEAR(rig.window->zoom(), 2.0f, 0.02f);
    KEEL_CHECK(rig.scene.size() == Size(100.0f, 60.0f));
    KEEL_CHECK_NEAR(rig.window->scale(), dpi * rig.window->zoom(), 1e-4f);
    KEEL_CHECK_NEAR(rig.window->size().width, 200.0f, 1.0f);
    // Pointer positions arrive in scene units.
    rig.scene.layoutIfNeeded();
    SendMessageW(rig.hwnd(), WM_MOUSEMOVE, 0, rig.at(10.0f, 10.0f));
    KEEL_REQUIRE(!rig.probe->events.empty());
    KEEL_CHECK_NEAR(rig.probe->events.back().scenePosition.x, 10.0f, 0.5f);
    KEEL_CHECK_NEAR(rig.probe->events.back().scenePosition.y, 10.0f, 0.5f);
    // A client area of other proportions zooms by the smaller ratio, and the scene keeps its size.
    rig.window->setPixelSize(static_cast<std::uint32_t>(std::lround(300.0f * dpi)), static_cast<std::uint32_t>(std::lround(90.0f * dpi)));
    KEEL_CHECK_NEAR(rig.window->zoom(), 1.5f, 0.02f);
    KEEL_CHECK(rig.scene.size() == Size(100.0f, 60.0f));
    KEEL_CHECK(rig.window->renderFrame(true));
    // Without a content size the scene takes the client size again.
    rig.window->setContentSize({});
    KEEL_CHECK_EQ(rig.window->zoom(), 1.0f);
    KEEL_CHECK_NEAR(rig.scene.size().width, 300.0f, 1.0f);
}

KEEL_TEST(ui_window_holds_limits_and_proportions_while_dragged) {
    platform::WindowOptions options = hiddenOptions();
    options.size = {300.0f, 150.0f};
    options.minimumSize = {100.0f, 50.0f};
    options.maximumSize = {400.0f, 0.0f};
    options.aspectRatio = 2.0f;
    Rig rig(options);
    KEEL_REQUIRE(rig.window != nullptr);
    const HWND hwnd = rig.hwnd();
    const DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
    KEEL_CHECK((style & WS_THICKFRAME) != 0);
    KEEL_CHECK((style & WS_MAXIMIZEBOX) == 0); // maximized, it would lose its proportions
    const UINT dpi = GetDpiForWindow(hwnd);
    const float scale = rig.window->dpiScale();
    const auto outer = [&](LONG width, LONG height) {
        RECT rect{0, 0, width, height};
        AdjustWindowRectExForDpi(&rect, style, FALSE, 0, dpi);
        return rect;
    };
    const auto pixels = [&](float dips) { return static_cast<LONG>(std::lround(dips * scale)); };
    // The limits reach Windows as track sizes with the frame included; there is no height limit.
    MINMAXINFO info{};
    SendMessageW(hwnd, WM_GETMINMAXINFO, 0, reinterpret_cast<LPARAM>(&info));
    const RECT smallest = outer(pixels(100.0f), pixels(50.0f));
    const RECT largest = outer(pixels(400.0f), 0);
    KEEL_CHECK_EQ(info.ptMinTrackSize.x, smallest.right - smallest.left);
    KEEL_CHECK_EQ(info.ptMinTrackSize.y, smallest.bottom - smallest.top);
    KEEL_CHECK_EQ(info.ptMaxTrackSize.x, largest.right - largest.left);
    KEEL_CHECK_EQ(info.ptMaxTrackSize.y, 0L);
    // Dragged, the client area keeps 2:1: a side edge sets the height, the bottom edge the width.
    const auto drag = [&](UINT edge, LONG width, LONG height) {
        RECT rect = outer(width, height);
        SendMessageW(hwnd, WM_SIZING, edge, reinterpret_cast<LPARAM>(&rect));
        const RECT frame = outer(0, 0);
        return SIZE{(rect.right - rect.left) - (frame.right - frame.left), (rect.bottom - rect.top) - (frame.bottom - frame.top)};
    };
    SIZE client = drag(WMSZ_RIGHT, 300, 400);
    KEEL_CHECK_EQ(client.cx, 300L);
    KEEL_CHECK_EQ(client.cy, 150L);
    client = drag(WMSZ_BOTTOM, 120, 140);
    KEEL_CHECK_EQ(client.cx, 280L);
    KEEL_CHECK_EQ(client.cy, 140L);
    // And the maximum width holds even in a corner drag that would pass it.
    client = drag(WMSZ_BOTTOMRIGHT, 5000, 10);
    KEEL_CHECK_EQ(client.cx, pixels(400.0f));
    KEEL_CHECK_EQ(client.cy, static_cast<LONG>(std::lround(static_cast<double>(pixels(400.0f)) / 2.0)));
}

KEEL_TEST(ui_window_embedded_takes_pixel_sizes_and_its_parents_scale) {
    Rig parentRig(hiddenOptions());
    KEEL_REQUIRE(parentRig.window != nullptr);
    platform::WindowOptions child = hiddenOptions();
    child.parent = parentRig.window->nativeHandle();
    child.size = {120.0f, 80.0f};
    Scene childScene;
    auto created = platform::Window::create(parentRig.nrt, child, childScene, *parentRig.renderer);
    KEEL_REQUIRE(created.ok());
    platform::Window& window = *created.value();
    const std::uint32_t width = window.pixelWidth();
    const float scale = window.dpiScale();
    // A child hears of a monitor change from its parent. The monitor did not change here, so nothing
    // may change with the message: not the scale, not the size.
    SendMessageW(static_cast<HWND>(window.nativeHandle()), WM_DPICHANGED_AFTERPARENT, 0, 0);
    KEEL_CHECK_EQ(window.dpiScale(), scale);
    KEEL_CHECK_EQ(window.pixelWidth(), width);
    // The host gives the child an exact pixel size, and a content size zooms what it shows.
    window.setPixelSize(240u, 160u);
    KEEL_CHECK_EQ(window.pixelWidth(), 240u);
    KEEL_CHECK_EQ(window.pixelHeight(), 160u);
    window.setContentSize({120.0f, 80.0f});
    KEEL_CHECK_NEAR(window.zoom(), 2.0f / scale, 1e-3f);
    KEEL_CHECK(childScene.size() == Size(120.0f, 80.0f));
    KEEL_CHECK(window.renderFrame(true));
    window.close();
}

namespace {

/// While it lives, systemPreferences() answers what the test says instead of Windows.
struct HeldPreferences {
    explicit HeldPreferences(bool highContrast) { set(highContrast); }
    ~HeldPreferences() { platform::setSystemPreferencesForTesting(std::nullopt); }
    HeldPreferences(const HeldPreferences&) = delete;
    HeldPreferences& operator=(const HeldPreferences&) = delete;
    void set(bool highContrast) {
        SystemPreferences preferences;
        preferences.highContrast = highContrast;
        platform::setSystemPreferencesForTesting(preferences);
    }
};

} // namespace

KEEL_TEST(ui_window_keeps_its_scene_s_system_preferences_current) {
    // What the person asks of every application through Windows (docs/VISUAL_SYSTEM.md §15). The
    // window puts it on its scene when it is made, again on each message a contrast theme turned on
    // or off sends, and at every tick, which is all an embedded window can count on. The test holds
    // the preferences itself: the machine's own are never changed.
    {
        // Unheld, Windows answers.
        HIGHCONTRASTW contrast{};
        contrast.cbSize = sizeof(contrast);
        const bool on = SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0) != FALSE &&
                        (contrast.dwFlags & HCF_HIGHCONTRASTON) != 0;
        KEEL_CHECK_EQ(platform::systemPreferences().highContrast, on);
    }
    HeldPreferences held(true);
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    KEEL_CHECK(rig.scene.systemPreferences().highContrast);
    int told = 0;
    static_cast<void>(rig.scene.addSystemObserver([&told] { ++told; }));
    for (const UINT message : {static_cast<UINT>(WM_SETTINGCHANGE), static_cast<UINT>(WM_SYSCOLORCHANGE), static_cast<UINT>(WM_THEMECHANGED)}) {
        const WPARAM what = message == WM_SETTINGCHANGE ? SPI_SETHIGHCONTRAST : 0;
        held.set(false);
        SendMessageW(rig.hwnd(), message, what, 0);
        KEEL_CHECK(!rig.scene.systemPreferences().highContrast);
        held.set(true);
        SendMessageW(rig.hwnd(), message, what, 0);
        KEEL_CHECK(rig.scene.systemPreferences().highContrast);
    }
    KEEL_CHECK_EQ(told, 6);
    SendMessageW(rig.hwnd(), WM_SETTINGCHANGE, SPI_SETHIGHCONTRAST, 0); // a message without a change
    KEEL_CHECK_EQ(told, 6);

    // An embedded window whose host passes on none of those messages finds the change at its tick.
    platform::WindowOptions child = hiddenOptions();
    child.parent = rig.window->nativeHandle();
    child.tickIntervalMs = 10;
    Scene childScene;
    auto created = platform::Window::create(rig.nrt, child, childScene, *rig.renderer);
    KEEL_REQUIRE(created.ok());
    const std::unique_ptr<platform::Window> embedded = std::move(created.value());
    KEEL_REQUIRE(embedded != nullptr);
    KEEL_CHECK(childScene.systemPreferences().highContrast);
    held.set(false);
    for (int i = 0; i < 400 && childScene.systemPreferences().highContrast; ++i) {
        static_cast<void>(platform::pumpMessages(false));
        Sleep(5);
    }
    KEEL_CHECK(!childScene.systemPreferences().highContrast);
}

namespace {

// A class name this test owns, registered against the test executable, so that no Keel window's
// class is touched. The procedures answer one message with a value naming which of them ran.
constexpr const wchar_t* kOwnedClassName = L"KeelTest.ClassReplacement";
constexpr UINT kWhichProcedure = WM_APP + 0x51;

LRESULT CALLBACK staleProcedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    return message == kWhichProcedure ? 1 : DefWindowProcW(hwnd, message, wParam, lParam);
}

LRESULT CALLBACK ownProcedure(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    return message == kWhichProcedure ? 2 : DefWindowProcW(hwnd, message, wParam, lParam);
}

WNDCLASSEXW ownedClass(WNDPROC procedure) {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = procedure;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kOwnedClassName;
    return wc;
}

WNDPROC ownedClassProcedure() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    return GetClassInfoExW(GetModuleHandleW(nullptr), kOwnedClassName, &wc) != 0 ? wc.lpfnWndProc : nullptr;
}

} // namespace

// A window's class is named "KeelWindow." and then the base address of the module this code is linked into,
// and it is registered against that module. The framework leans on both, so that two Keel bundles in one
// process never share a class. Since 2026-11-13 a product leans on them too: A Moment In Time finds its own
// editor's window among its host's by exactly these two properties (its typing_guard.cpp, D-083), for want
// of an accessor from an editor to its window. This test is what tells whoever changes either.
KEEL_TEST(ui_window_class_is_named_for_its_module_and_registered_against_it) {
    Rig rig(hiddenOptions());
    KEEL_REQUIRE(rig.window != nullptr);
    wchar_t buffer[128] = {};
    const int length = GetClassNameW(rig.hwnd(), buffer, 128);
    KEEL_REQUIRE(length > 0);
    const std::wstring name(buffer, static_cast<std::size_t>(length));
    // The window code is linked statically into this test program, so "its module" is the program.
    const HMODULE module = GetModuleHandleW(nullptr);
    std::wstring expected = L"KeelWindow.";
    const auto base = reinterpret_cast<std::uintptr_t>(module);
    for (int shift = static_cast<int>(sizeof(base)) * 8 - 4; shift >= 0; shift -= 4) {
        expected.push_back(L"0123456789abcdef"[(base >> shift) & 0xf]);
    }
    KEEL_CHECK(name.rfind(L"KeelWindow.", 0) == 0);
    KEEL_CHECK(name == expected);
    KEEL_CHECK(reinterpret_cast<HMODULE>(GetClassLongPtrW(rig.hwnd(), GCLP_HMODULE)) == module);
}

// Windows does not unregister a DLL's classes when it unloads, and a DLL loaded next can land at the
// freed base, where it finds the old class under its own base-derived name with a procedure pointing
// into its own, unrelated code. The window's registration goes through this helper; the stale class is
// played here by a registration of the same name and instance with another procedure.
KEEL_TEST(ui_window_class_registration_replaces_a_class_left_by_an_unloaded_module) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW stale = ownedClass(&staleProcedure);
    KEEL_REQUIRE(RegisterClassExW(&stale) != 0);

    // A class running another procedure is replaced, and windows made from it run the new one.
    KEEL_CHECK(platform::detail::registerWindowClass(ownedClass(&ownProcedure)).ok());
    KEEL_CHECK(ownedClassProcedure() == &ownProcedure);
    HWND hwnd = CreateWindowExW(0, kOwnedClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, nullptr);
    KEEL_REQUIRE(hwnd != nullptr);
    KEEL_CHECK(SendMessageW(hwnd, kWhichProcedure, 0, 0) == 2);

    // A class running the same procedure is kept. The window alive on it would make an unregister
    // fail, so success here means the class was left alone.
    KEEL_CHECK(platform::detail::registerWindowClass(ownedClass(&ownProcedure)).ok());
    KEEL_CHECK(ownedClassProcedure() == &ownProcedure);

    // A foreign class that still has windows cannot be replaced, and that is reported, not ignored.
    KEEL_CHECK_FALSE(platform::detail::registerWindowClass(ownedClass(&staleProcedure)).ok());
    KEEL_CHECK(ownedClassProcedure() == &ownProcedure);
    KEEL_CHECK(SendMessageW(hwnd, kWhichProcedure, 0, 0) == 2);

    KEEL_CHECK(DestroyWindow(hwnd) != 0);
    KEEL_CHECK(UnregisterClassW(kOwnedClassName, instance) != 0);

    // No class at all: a plain registration.
    KEEL_CHECK(platform::detail::registerWindowClass(ownedClass(&ownProcedure)).ok());
    KEEL_CHECK(ownedClassProcedure() == &ownProcedure);
    KEEL_CHECK(UnregisterClassW(kOwnedClassName, instance) != 0);
}

// The work area an editor with nothing recorded opens within (ui::EditorSizing::opening) comes back in
// the DPI awareness of the window it is asked about, whatever the asking thread's: a host that is not
// per-monitor aware sees its desk at 96 dpi, and its scale says 1, so the two must agree. Checked
// against what the system says of its primary monitor in each context.
KEEL_TEST(ui_window_work_area_speaks_the_awareness_of_the_window_asked_about) {
    const DPI_AWARENESS_CONTEXT was = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    RECT physical{};
    KEEL_REQUIRE(SystemParametersInfoW(SPI_GETWORKAREA, 0, &physical, 0) != FALSE);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_UNAWARE);
    RECT unawareArea{};
    KEEL_REQUIRE(SystemParametersInfoW(SPI_GETWORKAREA, 0, &unawareArea, 0) != FALSE);
    const HWND unaware = CreateWindowExW(0, L"STATIC", L"unaware", WS_OVERLAPPEDWINDOW, physical.left, physical.top, 200, 100, nullptr,
                                         nullptr, GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(unaware != nullptr);
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HWND aware = CreateWindowExW(0, L"STATIC", L"aware", WS_OVERLAPPEDWINDOW, physical.left, physical.top, 200, 100, nullptr, nullptr,
                                       GetModuleHandleW(nullptr), nullptr);
    KEEL_REQUIRE(aware != nullptr);

    const platform::WorkArea seenAware = platform::workArea(aware);
    const platform::WorkArea seenUnaware = platform::workArea(unaware); // asked from a per-monitor thread
    std::printf("      system dpi %u: the work area %u x %u to an aware window, %u x %u to an unaware one\n", GetDpiForSystem(),
                seenAware.width, seenAware.height, seenUnaware.width, seenUnaware.height);
    KEEL_CHECK_EQ(seenAware.width, static_cast<std::uint32_t>(physical.right - physical.left));
    KEEL_CHECK_EQ(seenAware.height, static_cast<std::uint32_t>(physical.bottom - physical.top));
    KEEL_CHECK_EQ(seenUnaware.width, static_cast<std::uint32_t>(unawareArea.right - unawareArea.left));
    KEEL_CHECK_EQ(seenUnaware.height, static_cast<std::uint32_t>(unawareArea.bottom - unawareArea.top));
    // The asking thread is left in its own context.
    KEEL_CHECK(AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2));
    // With no window, and none active on this thread, the primary monitor in the thread's context.
    if (GetActiveWindow() == nullptr) {
        const platform::WorkArea primary = platform::workArea(nullptr);
        KEEL_CHECK_EQ(primary.width, static_cast<std::uint32_t>(physical.right - physical.left));
        KEEL_CHECK_EQ(primary.height, static_cast<std::uint32_t>(physical.bottom - physical.top));
    }
    DestroyWindow(aware);
    DestroyWindow(unaware);
    SetThreadDpiAwarenessContext(was);
}
