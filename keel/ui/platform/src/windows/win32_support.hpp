#pragma once

#include <keel/base/result.hpp>
#include <keel/ui/core/events.hpp>
#include <keel/ui/core/files.hpp>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#include <windows.h>

#include <ole2.h> // WIN32_LEAN_AND_MEAN leaves OLE out of windows.h

// Shared Win32 helpers for the platform backend: the UTF-8 / UTF-16 conversions every Windows
// adapter needs, a minimal COM reference holder, and the two services the window offers on top of
// its message loop (the Common Item Dialog and an OLE drop target). Internal to this module.

namespace keel::ui::platform::detail {

inline std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int length = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(std::max(length, 0)), L'\0');
    if (length > 0) {
        MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), length);
    }
    return out;
}

inline std::wstring widen(const char* utf8) { return widen(utf8 == nullptr ? std::string_view{} : std::string_view(utf8)); }

inline std::string narrow(const wchar_t* wide) {
    if (wide == nullptr || *wide == L'\0') {
        return {};
    }
    const int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(std::max(length - 1, 0)), '\0');
    if (length > 1) {
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), length, nullptr, nullptr);
    }
    return out;
}

/// Owns one COM interface pointer (the module's own edition of the pattern the WASAPI and D3D11
/// backends each keep; move-only, never adds a reference of its own).
template <class T>
class ComRef {
public:
    ComRef() = default;
    ~ComRef() { reset(); }
    ComRef(const ComRef&) = delete;
    ComRef& operator=(const ComRef&) = delete;
    ComRef(ComRef&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ComRef& operator=(ComRef&& other) noexcept {
        if (this != &other) {
            reset();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    [[nodiscard]] T* get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    T& operator*() const noexcept { return *ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }
    /// Releases what is held and hands out the slot, so a second query cannot leak the first.
    T** put() noexcept {
        reset();
        return &ptr_;
    }
    void** putVoid() noexcept { return reinterpret_cast<void**>(put()); }
    void reset() noexcept {
        if (ptr_ != nullptr) {
            ptr_->Release();
            ptr_ = nullptr;
        }
    }

private:
    T* ptr_ = nullptr;
};

/// Registers `windowClass` against its `hInstance`, keeping or replacing a class already registered
/// under the same name and instance. Windows does not unregister a DLL's classes when it is unloaded,
/// and a DLL loaded afterwards can be given the freed base address, so a class named after a module's
/// base can be one a previous, unloaded module left behind. A class whose window procedure is
/// `windowClass.lpfnWndProc` is kept (it is this code's own); one whose procedure is anything else is
/// unregistered and registered again with `windowClass`. Any failure is reported, never taken as
/// success: creating windows from a class this code does not own is the defect this exists to stop.
/// Not thread-safe for one name: the caller serialises calls (the window does it with a static).
base::Status registerWindowClass(const WNDCLASSEXW& windowClass);

/// Runs a native file dialog owned by `owner`, which must be a top-level window (a plugin's
/// editor is a child, so its root is the one that owns the dialog), and fills `out`. Returns
/// false when the user cancelled or the dialog could not be created; `out` is cleared either
/// way. Blocks in the platform's own modal loop, so the caller must not be inside scene
/// routing. The calling thread must be in a single-threaded apartment.
bool runFileDialog(HWND owner, const FileDialogRequest& request, FileDialogResult& out);

/// What a drop target reports to; the window implements it.
class DropSink {
public:
    virtual ~DropSink() = default;
    /// `screen` is in screen pixels. Returns true when the scene takes a drop there.
    virtual bool fileDrag(DropKind kind, POINT screen, const std::vector<std::string>& paths) = 0;
};

/// Registers an OLE drop target for files on `hwnd`, reporting to `sink`. Returns the target,
/// which the caller revokes and releases with revokeFileDrops, or null when registration failed
/// (the thread has no OLE apartment, or the window already has a target).
[[nodiscard]] IDropTarget* registerFileDrops(HWND hwnd, DropSink& sink);
/// Revokes and releases a target from registerFileDrops; the sink is not touched again after this.
void revokeFileDrops(HWND hwnd, IDropTarget* target);

/// What a drag of files out of a Keel window carries: the paths as CF_HDROP, a wide DROPFILES list,
/// which is the shape Explorer hands every application it drags files into. Its reference count
/// starts at one; the caller releases it.
[[nodiscard]] IDataObject* createFileDataObject(const std::vector<std::string>& paths);
/// The drop source of such a drag: Escape cancels it, and letting go of the mouse drops it.
[[nodiscard]] IDropSource* createFileDropSource();
/// Drags `paths`, offered as a copy, in the platform's own modal loop, which runs until the button
/// is released or Escape is pressed. True when something took the files. The calling thread must be
/// in a single-threaded apartment with OLE initialised, and not inside scene routing.
bool runFileDrag(const std::vector<std::string>& paths);

/// Whether the button a drag is made with is physically held now: the window reads it before it
/// starts a drag. Tests replace the probe with one that says no, so that a person holding the
/// button on this machine while tests run can never start a real drag of a test's files.
using ButtonProbe = bool (*)() noexcept;
[[nodiscard]] bool primaryButtonHeld() noexcept;
/// Installs `probe` (null restores the real one) and returns the one it replaced.
ButtonProbe replacePrimaryButtonProbe(ButtonProbe probe) noexcept;

/// What a window calls once it has decided to start a drag: runFileDrag, unless a test has put a
/// stand-in in its place. A test that exercises the decision puts one there, so that even a guard
/// that regresses can never start a real drag of a test's files on this machine.
using FileDragRunner = bool (*)(const std::vector<std::string>& paths);
bool startFileDrag(const std::vector<std::string>& paths);
/// Installs `runner` (null restores runFileDrag) and returns the one it replaced.
FileDragRunner replaceFileDragRunner(FileDragRunner runner) noexcept;

} // namespace keel::ui::platform::detail
