#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/ui/core/scene.hpp>
#include <keel/ui/gpu/renderer.hpp>

#include <cstdint>
#include <memory>
#include <optional>

// Native windows (docs/UI_DESIGN.md §10, R-UI-04): a top-level window for standalone use or a
// child window inside a host-provided parent for plugin editors. A Window hosts one Scene,
// renders it with a Renderer into its swap chain, translates native input into scene events,
// tracks the monitor's scale and paces frames. Backends: Win32 (Windows); Cocoa follows (M11).
// Threads: Control (the thread that created the window, which must run its message loop).

namespace keel::ui::platform {

class Window;

struct WindowOptions {
    const char* title = "Keel";
    Size size{800.0f, 600.0f};       ///< client size in device-independent pixels
    Size minimumSize{120.0f, 80.0f}; ///< top-level windows only
    /// Top-level windows only; an axis at zero is unlimited.
    Size maximumSize{};
    /// Top-level windows only: the client area's width over its height, held while the person drags
    /// an edge or a corner; zero leaves the proportions free. A window that holds them, or zooms its
    /// content, has no maximize button, since a maximized window takes the desk's proportions.
    float aspectRatio = 0.0f;
    /// When set, the scene keeps this size and the window magnifies it to fill the client area, by
    /// the smaller of the two axis ratios: an editor that zooms rather than reflows. Empty, the scene
    /// takes the client size.
    Size contentSize{};
    bool resizable = true;
    bool decorated = true;  ///< frame and title bar (top-level only)
    bool visible = true;
    void* parent = nullptr; ///< native parent handle (HWND): creates an embedded child window
    bool vsync = true;
    std::uint32_t tickIntervalMs = 0; ///< when non-zero, WindowListener::onTick fires at this rate
    /// Registers the window for files dragged in from the desktop, which the scene routes to
    /// whichever element takes them (Element::onDrop). Off for a window whose host handles drags
    /// itself. Registration can still fail (a thread without the platform's drag apparatus);
    /// Window::acceptsFileDrops reports what happened.
    bool acceptFileDrops = true;
    bool hostKeyboard = false;
};

class WindowListener {
public:
    virtual ~WindowListener() = default;
    /// The user asked to close a top-level window; the default closes it.
    virtual bool onCloseRequested(Window& window) {
        static_cast<void>(window);
        return true;
    }
    /// The client area changed; `size` in device-independent pixels.
    virtual void onResized(Window& window, Size size) {
        static_cast<void>(window);
        static_cast<void>(size);
    }
    /// The monitor's scale changed (Window::dpiScale). A top-level window keeps its size in
    /// device-independent pixels by itself; an embedded one cannot resize its parent, so its host
    /// hears about it here and asks the plugin host for the size that keeps the editor's layout.
    virtual void onScaleChanged(Window& window, float scale) {
        static_cast<void>(window);
        static_cast<void>(scale);
    }
    /// Periodic, on the window's thread, at WindowOptions::tickIntervalMs.
    virtual void onTick(Window& window) { static_cast<void>(window); }
    /// A command added with Window::addMenuCommand was chosen from the window's menu.
    virtual void onMenuCommand(Window& window, std::uint32_t command) {
        static_cast<void>(window);
        static_cast<void>(command);
    }
    /// Every key event, before the scene sees it; true consumes it and the scene never does. What
    /// lets the owner of a top-level window keep a shortcut of its own - a standalone application's
    /// settings - whichever element has the focus. The default passes everything on.
    virtual bool onKey(Window& window, const KeyEvent& event) {
        static_cast<void>(window);
        static_cast<void>(event);
        return false;
    }
    /// A frame could not be drawn or shown. Told when frames start failing, not once a frame. The window
    /// keeps what it last showed, keeps owing what it would have drawn, and tries again four times a
    /// second, whole; nothing is asked of the owner. `error` is the renderer's: gpu::isDeviceLost(error)
    /// means the graphics device went away and could not be made again yet. Until 2026-11-12 a failed
    /// frame was dropped without a word and the window stayed on its last picture.
    virtual void onRenderFailed(Window& window, const base::Error& error) {
        static_cast<void>(window);
        static_cast<void>(error);
    }
    /// Frames are being drawn again after onRenderFailed.
    virtual void onRenderRestored(Window& window) { static_cast<void>(window); }
};

class Window : public SceneHost {
public:
    /// Creates the native window and its render target. The scene and renderer outlive it. On
    /// Windows the calling thread's DPI awareness is switched to per-monitor v2 (or to the
    /// parent's context for an embedded child) and left there.
    [[nodiscard]] static base::Result<std::unique_ptr<Window>> create(const base::NonRealtime& nrt,
                                                                      const WindowOptions& options, Scene& scene,
                                                                      gpu::Renderer& renderer);
    ~Window() override = default;

    [[nodiscard]] virtual void* nativeHandle() const noexcept = 0;
    [[nodiscard]] virtual Scene& scene() const noexcept = 0;
    /// Client size in device-independent pixels at the monitor's scale.
    [[nodiscard]] virtual Size size() const noexcept = 0;
    /// Device pixels per scene unit: the monitor's scale times the content zoom.
    [[nodiscard]] virtual float scale() const noexcept = 0;
    /// Device pixels per device-independent pixel of the monitor the window is on.
    [[nodiscard]] virtual float dpiScale() const noexcept = 0;
    /// The magnification of WindowOptions::contentSize; 1 when the window has no content size.
    [[nodiscard]] virtual float zoom() const noexcept = 0;
    /// The client area in device pixels.
    [[nodiscard]] virtual std::uint32_t pixelWidth() const noexcept = 0;
    [[nodiscard]] virtual std::uint32_t pixelHeight() const noexcept = 0;
    /// Sets the client area in device-independent pixels.
    virtual void setSize(Size size) = 0;
    /// Sets the client area in device pixels, the unit a plugin host negotiates in.
    virtual void setPixelSize(std::uint32_t width, std::uint32_t height) = 0;
    /// WindowOptions::contentSize after creation; an empty size lays the scene out at the client
    /// size again.
    virtual void setContentSize(Size size) = 0;
    /// WindowOptions::minimumSize, maximumSize and aspectRatio after creation (top-level windows).
    virtual void setSizeLimits(Size minimum, Size maximum, float aspectRatio) = 0;
    virtual void setTitle(const char* title) = 0;
    virtual void show() = 0;
    virtual void hide() = 0;
    virtual void close() = 0;
    [[nodiscard]] virtual bool isOpen() const noexcept = 0;
    /// The swap chain target the window renders into (readback for tests and screenshots); null
    /// once the window closed.
    [[nodiscard]] virtual gpu::RenderTarget* renderTarget() const noexcept = 0;
    virtual void setListener(WindowListener* listener) noexcept = 0;

    /// The most commands a window's menu takes (Window::addMenuCommand).
    static constexpr std::uint32_t kMaxMenuCommands = 64;
    /// Adds a command to the window's own menu - on Windows the one its title bar opens, after a
    /// separator above the first command added - and the listener hears it chosen through
    /// onMenuCommand. `text` is UTF-8; a tab separates a shortcut shown at the right ("Settings\tCtrl+,").
    /// `command` identifies it, below kMaxMenuCommands. False for an embedded window, one without
    /// a title bar, and where the platform has no such menu.
    virtual bool addMenuCommand(std::uint32_t command, const char* text) {
        static_cast<void>(command);
        static_cast<void>(text);
        return false;
    }
    /// Shows a check mark beside a command added with addMenuCommand, or takes it away.
    virtual void setMenuCommandChecked(std::uint32_t command, bool checked) {
        static_cast<void>(command);
        static_cast<void>(checked);
    }

    /// Whether files dragged in from the desktop reach the scene: `WindowOptions::acceptFileDrops`
    /// was asked for and the platform's registration succeeded. Whether the window can also show
    /// native file dialogs, or drag files out, is `Scene::fileDialogsAvailable` and
    /// `Scene::fileDragsAvailable` (docs/UI_DESIGN.md §10).
    [[nodiscard]] virtual bool acceptsFileDrops() const noexcept = 0;

    /// Advances the scene's clock, paints when needed (always when `force`) and presents.
    /// Returns true when a frame was drawn. The message loop calls this on paint messages.
    virtual bool renderFrame(bool force = false) = 0;
    [[nodiscard]] virtual std::uint64_t frameCount() const noexcept = 0;
    /// Frames that could not be drawn or shown since the window was made (WindowListener::onRenderFailed).
    [[nodiscard]] virtual std::uint64_t failedFrameCount() const noexcept { return 0; }
    [[nodiscard]] virtual const gpu::FrameStats& lastFrameStats() const noexcept = 0;
};

/// Claims what the window layer's platform services need of this thread, for as long as it runs:
/// on Windows the single-threaded apartment that native file dialogs and drag-and-drop require.
/// Harmless to call more than once, and harmless where a window is never created. An application
/// calls it before it starts anything else, because a library that commits the thread to another
/// apartment first (an audio backend, say) wins, and then windows on this thread report no file
/// dialogs and take no dropped files. A plugin does not call it: the host owns its thread.
void prepareThread() noexcept;

/// Dispatches pending native messages on this thread; `wait` blocks until one arrives.
/// Returns false when the thread received a quit request.
bool pumpMessages(bool wait);

/// Runs the message loop until `window` closes.
void runUntilClosed(Window& window);

/// Seconds on a monotonic clock, the time base of scene animations.
[[nodiscard]] double now() noexcept;

/// The scale a window made on this thread would most likely start with, before there is a window
/// to ask: the system's, in the thread's DPI awareness. A plugin adapter answers a host's size
/// question with it while the host has not yet given the editor a parent.
[[nodiscard]] float systemScale() noexcept;

/// A monitor's work area - the desk less the taskbar and any other bar docked at an edge - in
/// device pixels.
struct WorkArea {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

/// The work area of the monitor nearest `window`, a native handle (HWND), measured in that window's
/// DPI awareness so that it speaks the unit the window's scale does. With no window: the monitor of
/// the calling thread's active window, else the primary monitor, in the thread's own awareness - where
/// a plugin host's editor most likely opens, asked before the host has given it a parent. Empty when
/// the platform cannot say. What an editor with no recorded size opens within
/// (ui::EditorSizing::opening).
[[nodiscard]] WorkArea workArea(void* window) noexcept;

/// A window's client area in device pixels.
struct ClientArea {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
};

/// The client area of the native window that `window`, an embedded window's own native handle
/// (HWND), sits in: what a plug-in host has actually allocated to an editor, whatever the host said
/// or left unsaid through the plug-in format. Measured in the embedded window's DPI awareness, so
/// that it speaks the unit Window::pixelWidth does. Empty when the window has no parent, or the
/// platform cannot say. What an adapter holds an editor's window to (docs/adr/0047, "The host's
/// allocation").
[[nodiscard]] ClientArea parentClientArea(void* window) noexcept;

/// What the person asks of every application through the operating system, read now
/// (docs/VISUAL_SYSTEM.md §15): on Windows, whether a contrast theme is on. The side that opens an
/// editor for a person puts it on the editor's scene before sizing the editor, as it remembers their
/// appearance; a Window keeps its scene's current from its creation on.
[[nodiscard]] SystemPreferences systemPreferences() noexcept;

/// What systemPreferences() answers in place of the operating system while one is set; nullopt asks
/// the operating system again. How a test sees a window, an editor or a plug-in follow a preference
/// without reading the machine's own settings or changing them. Not for products.
void setSystemPreferencesForTesting(std::optional<SystemPreferences> preferences) noexcept;

} // namespace keel::ui::platform
