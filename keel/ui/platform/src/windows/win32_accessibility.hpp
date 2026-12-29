#pragma once

#include <keel/ui/core/scene.hpp>

#include <windows.h>

#include <unknwn.h> // IUnknown: WIN32_LEAN_AND_MEAN leaves COM out of windows.h

// The Windows accessibility bridge (docs/UI_DESIGN.md §10, docs/adr/0023-accessibility-model.md):
// a UI Automation provider over the scene's SemanticSurface, so Narrator, NVDA and JAWS can read
// and operate a Keel product's editor in the standalone application and inside a plugin host.
//
// The bridge holds identities, never elements, so it survives everything a screen reader does to
// it: it keeps references for minutes, and a host may destroy the editor's window underneath it.
// Internal to this module; a product reaches none of it.

namespace keel::ui::platform::detail {

/// The server-side provider tree for one window. Created with the window and destroyed with it;
/// a screen reader may still hold interface pointers into it afterwards, which is why the object
/// detaches rather than simply dying.
class AccessibilityBridge;

/// Creates the bridge for `hwnd` over `scene`. Never fails in a way the window must handle: when
/// UI Automation is unavailable the window simply has no accessible object, which is what it had
/// before this existed.
[[nodiscard]] AccessibilityBridge* createAccessibility(HWND hwnd, Scene& scene);

/// Answers WM_GETOBJECT. Returns false when the request is not UI Automation's (an MSAA client
/// asking for OBJID_CLIENT, say), and the window should fall through to DefWindowProc.
[[nodiscard]] bool accessibilityGetObject(AccessibilityBridge* bridge, WPARAM wParam, LPARAM lParam, LRESULT& result);

/// Tells the bridge the window has gone. The providers stay alive until the clients holding them
/// let go, answering every call with a failure from here on. UI Automation is told to drop its own
/// references by a POSTED message, never from inside this call: UiaDisconnectProvider is
/// documented to fail with RPC_E_CANTCALLOUT_ININPUTSYNCCALL while a SendMessage is being handled,
/// and WM_DESTROY is delivered by SendMessage.
void destroyAccessibility(AccessibilityBridge* bridge);

/// The window's device pixels per scene unit, which the bridge maps element rectangles with: the
/// monitor's scale times the window's content zoom. Until it is told, the bridge uses the monitor's.
void setAccessibilityScale(AccessibilityBridge* bridge, float scale) noexcept;

/// True when this window has a server-side provider a client could reach; for tests and
/// diagnostics.
[[nodiscard]] bool accessibilityAvailable(HWND hwnd) noexcept;

/// The root provider, with a reference the caller releases. This is what the WM_GETOBJECT answer
/// hands to UI Automation, and what a test drives directly: UiaReturnRawElementProvider answers 0
/// while no client is listening, which is correct - there is nobody to give a provider to - and
/// leaves the message path untestable without a screen reader attached.
[[nodiscard]] IUnknown* accessibilityRoot(AccessibilityBridge* bridge);

} // namespace keel::ui::platform::detail
