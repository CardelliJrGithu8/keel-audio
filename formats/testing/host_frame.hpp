#pragma once

// A plug-in host's window, for the adapters' tests (Windows). The window an editor is put in, with
// exactly the client area the host allocates, made BEFORE the editor is attached: the contract of
// docs/adr/0047-resizable-editors.md, "The host's allocation". A fixture that sized its frame after
// attaching hid an uncovered strip from the first repair of that defect (Inside your Head,
// 2026-10-29), so nothing here repairs a frame behind a test's back.

#include <windows.h>

namespace keel::formats::testing {

/// A host's plug-in window, the way a probe and a DAW make one: a captioned, sizable frame whose
/// client area is the editor's. Created hidden at the work area's corner `work` names.
[[nodiscard]] inline HWND createHostFrame(const RECT& work) {
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"KeelHostFrame";
        registered = RegisterClassExW(&wc) != 0;
    }
    return CreateWindowExW(0, L"KeelHostFrame", L"keel host frame", WS_OVERLAPPEDWINDOW, work.left, work.top, 400, 300, nullptr, nullptr,
                           GetModuleHandleW(nullptr), nullptr);
}

/// A host's frame on the primary monitor's work area.
[[nodiscard]] inline HWND createHostFrame() {
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (GetMonitorInfoW(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor) == FALSE) {
        return nullptr;
    }
    return createHostFrame(monitor.rcWork);
}

/// A size in device pixels, as a window's client area has one.
struct Pixels {
    LONG width = 0;
    LONG height = 0;
    friend bool operator==(const Pixels&, const Pixels&) = default;
};

[[nodiscard]] inline Pixels clientOf(HWND window) {
    RECT client{};
    GetClientRect(window, &client);
    return {client.right, client.bottom};
}

/// Gives a host's frame exactly `width` x `height` device pixels of client area: what the host
/// allocates to the editor. False when Windows would not give it, so that a test says so instead of
/// passing on another size.
[[nodiscard]] inline bool allocate(HWND frame, LONG width, LONG height) {
    RECT outer{0, 0, width, height};
    AdjustWindowRectExForDpi(&outer, static_cast<DWORD>(GetWindowLongPtrW(frame, GWL_STYLE)), FALSE, 0, GetDpiForWindow(frame));
    RECT at{};
    GetWindowRect(frame, &at);
    SetWindowPos(frame, nullptr, at.left, at.top, outer.right - outer.left, outer.bottom - outer.top, SWP_NOZORDER | SWP_NOACTIVATE);
    return clientOf(frame) == Pixels{width, height};
}

/// The thread in per-monitor DPI awareness while it lives, as a host's UI thread is: device pixels
/// are then the monitor's own, at whatever scale the machine runs.
struct PerMonitorThread {
    DPI_AWARENESS_CONTEXT was = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    PerMonitorThread() = default;
    ~PerMonitorThread() { SetThreadDpiAwarenessContext(was); }
    PerMonitorThread(const PerMonitorThread&) = delete;
    PerMonitorThread& operator=(const PerMonitorThread&) = delete;
};

} // namespace keel::formats::testing
