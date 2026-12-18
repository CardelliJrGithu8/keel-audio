# ADR-0047 — Resizable editors: a product size policy, device pixels at the boundary, the size saved with the project

Status: accepted (M64, 2026-09-14); real-host acceptance remains open (docs/hosts/).
Amends: ADR-0010 (format adapters), ADR-0011 (UI strategy), ADR-0014 (state).

## Context

Both plug-in adapters opened fixed-size editors: CLAP's `can_resize` and VST3's `canResize` answered
no, and the standalone window had no sizing frame. People expect to resize a plug-in window, and hosts
expect a resizable editor to answer size questions consistently. CLAP calls `adjust_size` while the
person drags and then `set_size`; VST3 calls `checkSizeConstraint` while dragging and `onSize` after.
A plug-in that wants another size asks through `clap_host_gui::request_resize` or
`IPlugFrame::resizeView`. On Windows both formats speak device pixels; Keel's layout works in
device-independent pixels at the monitor's scale.

Commercial editors resize in two ways: a layout that uses the room it is given, and a fixed design that
is magnified. Products need both, and neither should need format code.

## Options

- **A (chosen):** the product's editor declares a size policy - Fixed, Reflow or Zoom, with limits -
  and every host of an editor uses one shared arithmetic.
- **B:** each adapter implements resizing and asks the editor for a minimum and a maximum. Rejected:
  three copies of the same rounding and proportion logic, and every copy a chance to give a host an
  answer that changes when it asks again, which some hosts loop on.
- **C:** zoom only. Rejected: editors with lists, analyzers and matrices want the room, not a larger
  picture of the same layout.

## Decision

- `ui::SizePolicy` on `ui::Editor`, set in `build()`. `Fixed` is the default, so every existing editor
  keeps its behaviour. `Reflow` allows any size between a minimum (by default the preferred size, below
  which fixed-size controls overlap) and an optional maximum, optionally in proportion. `Zoom` keeps the
  preferred layout and magnifies it within a range.
- `ui::EditorSizing` is the arithmetic, in device pixels. `fit()` gives the same answer when asked
  again, never grows a proposal that is not below the minimum, holds proportions with the width as
  master (height = round(width × ratio), the only rule that stays a fixed point under rounding), and
  caps an edge at 16384 pixels, a Direct3D 11 texture's limit. `pixels(geometry)` and
  `geometry(pixels)` round-trip exactly.
- `platform::Window` takes exact pixel sizes (`setPixelSize`). With a content size
  (`WindowOptions::contentSize`), the scene keeps that size and the window magnifies it by the smaller
  axis ratio. Pointer, drop and accessibility coordinates are divided by the magnification, so the scene
  never learns it is zoomed. A top-level window holds a minimum, a maximum and an aspect ratio while
  dragged (`WM_GETMINMAXINFO`, `WM_SIZING`). An embedded window takes its parent's DPI change
  (`WM_DPICHANGED_AFTERPARENT`) and tells its listener, rather than resizing a parent it does not own.
- **CLAP.** The adapter answers `can_resize`, `get_resize_hints`, `adjust_size` and `set_size` from the
  policy. It accepts `set_scale` for sizes asked before `set_parent`. After parenting, the window's
  monitor scale wins, and a size that differs is requested from the host on its next main-thread turn,
  not from inside `set_parent`.
- **VST3.** The adapter answers `canResize`, `checkSizeConstraint` and `onSize` from the policy. It
  uses the host's content scale before `attached`, and asks its frame with `resizeView` from `attached`
  when the monitor differs. A host that accepts a `resizeView` without calling `onSize` still gets the
  editor at the size it accepted.
- The product's own `Editor::requestLayoutSize` / `requestZoom`, and a monitor change, travel through
  `HostLink::requestResize` (client device-independent pixels) to `request_resize` or `resizeView`.
- **State.** `processor::Instance::EditorState` (layout width, height, zoom) is saved under `editor` in
  the Project and Duplicate contexts, never in a preset, and restored by loads in those contexts. A size
  no window could have had is ignored without failing the load: the sound is what a project needs back.
  Only a size a person or the product chose is recorded. Carrying a size to another monitor scale is
  not a choice, so a project whose editor was never resized follows a product's future preferred size.
- **Standalone.** The app's window is resizable within the policy and records the size in the session.
- **Examples.** The reference chain zooms (0.75 to 2), the poly synth reflows, and `keel new --editor`
  scaffolds a reflowing editor.

## Consequences

- A Fixed editor behaves as before: a host may confirm its size and nothing else.
- `processor::Instance` and `ui::Editor` gained members, so SDK consumers rebuild. The SDK promises no
  binary layout.
- Not done: floating editor windows, Cocoa (M11), a size-menu widget. Host quirks during live resizing
  are found only in hosts; the Ableton Live 12 checklist gained resize steps, and a CLAP host is still
  needed.

## Verification

- `ui_editor_sizing_*`: every policy, and the fixed-point, round-trip and never-grow properties over
  8 policies, 7 scales and 2 100 proposals each.
- `ui_window_*`: pixel sizes, content zoom with pointer mapping, the drag's track sizes and aspect
  ratio, and an embedded window's pixel size and DPI message.
- `processor_state_keeps_the_editor_size_in_projects_not_presets`.
- `clap_gui_extension_hosts_the_editor` and `clap_gui_resizes_a_reflowing_editor_with_the_host`: hints,
  adjust, `set_size` to the pixel, host and product requests, refusal, and reopening at the recorded
  size.
- `vst3_view_hosts_the_editor` and `vst3_view_resizes_through_its_frame_and_the_state_keeps_the_size`:
  constraint, `onSize`, `resizeView` with and without the host's `onSize`, refusal, and a project
  reopened at another scale.
- `poly_synth_editor_reflows_when_its_window_grows`.

STATE.md records the four legs, AddressSanitizer and the SDK leg.

## Amendment (2026-10-21): an editor with nothing recorded opens within its monitor

**Context.** Inside your Head's editor prefers 1280 x 800 and zooms 0.75 to 2. On the owner's laptop, 2560 x 1600 at
200 % (1280 x 800 dips), it opened with nothing recorded at the preferred size, which is the whole screen. Live's
frame, with its title bar, held a client area of 2560 x 1559, and the editor's bottom strip - its footer and monitor
banner - was cut off (measured by Inside your Head's session, 2026-10-21). A host resize to 0.85 was right; only the
opening size was wrong. The product could not fix it itself: a size written into the instance when its editor opens
would change what a project saves. The adapters know the host's window when it is attached, so the fix is here.

**Options.**
- **A (chosen):** with nothing recorded, a resizable editor opens at the largest size its policy allows within the
  room its monitor has, and never above its preferred size. The room is the monitor's work area less an allowance
  for the host's frame. `EditorSizing::opening` is the rule and the adapters apply it.
- **B:** a product declares a smaller preferred size. Rejected: the size then fits one screen and not the next,
  which is the cliff `SizePolicy::minimum`'s comment warns about.
- **C:** open at the largest allowed size, above the preferred size too, so a large screen gets a magnified editor.
  Rejected: on every big screen it changes what opens, a change nobody asked for, and the preferred size stops
  meaning what its product meant by it.

**Decision.**
- `EditorSizing::opening(stored, room, scale)`. A Fixed editor, or one with a size recorded, opens as `restore` says,
  even when the room cannot hold it: a size someone chose is theirs. Otherwise the preferred size opens when it fits,
  and the largest allowed size within both the room and the preferred size opens when it does not. It is never below
  the policy's smallest. An empty room, one the platform could not measure, changes nothing.
- `EditorSizing::room(workArea, scale)` is the work area less `kHostFrame`, 16 x 80 dips. Windows' sizable caption
  frame adds 16 x 39 dips at 96 dpi, and less at higher scales (13 x 35.5 at 192 dpi, measured with
  `AdjustWindowRectExForDpi` on Windows 11). The other 41 dips of height are for a host's own strip above or below the
  editor, a preset bar or a device header. That strip is a judgement: no host's chrome was measured.
- `platform::workArea(window)` is the work area of the monitor nearest a window, measured in that window's DPI
  awareness. With no window, it is the monitor of the thread's active window, else the primary monitor.
- **VST3.** Before `attached`, `getSize` fits the room of the monitor the host most likely opens the editor on, at the
  host's content scale. In `attached` it fits again on the parent's monitor at the window's scale. A size that differs
  from what `getSize` said is asked of the frame with `resizeView`, as a scale difference already was.
- **CLAP.** `get_size` before `set_parent`, and `set_parent`, do the same. A difference goes to `request_resize` on the
  host's next main-thread turn.
- **While nobody chooses.** A monitor change of scale fits the editor to its new monitor until a person or the
  product chooses a size. Then the editor keeps that size, as before. **NOT VERIFIED:** no test reaches this
  path. This machine has one monitor, and an embedded window re-reads its real DPI when told of a change, so a
  message alone changes nothing (`ui_window_embedded_takes_pixel_sizes_and_its_parents_scale`).
- **Only a change is a choice.** A host's `onSize` or `set_size` that confirms the size the editor already has records
  nothing. Hosts confirm after attaching. Before this, a confirmation recorded the size, so a project would have kept
  whatever its first monitor allowed. A size the product asks for is recorded when the host accepts it, even when the
  editor already had it.

**Consequences.**
- Nothing a project saves changes, and a project with a recorded size opens exactly as before. A Fixed editor is
  unchanged.
- An editor that fits its monitor opens exactly as before. Only one larger than its room opens smaller. It records
  nothing, so on a larger screen it opens at its preferred size again.
- Not done: the standalone application's window. It opens at the restored size on its own monitor, as before.

**Verification.**
- `ui_editor_sizing_an_editor_with_nothing_recorded_opens_within_its_room`: the owner's case. With the taskbar
  hidden, the work area is 2560 x 1600 and the editor opens at 2304 x 1440, zoom 0.90. With a 48-dip taskbar, the
  work area is 2560 x 1504 and the editor opens at 2151 x 1344, zoom 0.84.
- `ui_editor_sizing_opening_is_the_largest_allowed_size_within_the_room`: six policies, seven scales and 4899 rooms
  each, 205 758 openings. Each is within the room and the preferred size, or the smallest when the room is below
  it. Each is the largest such size, to the pixel, and comes back unchanged from `fit`.
- `ui_editor_sizing_a_recorded_size_and_a_fixed_editor_open_as_they_are` and
  `ui_editor_sizing_the_room_is_the_work_area_less_a_hosts_frame`.
- `ui_window_work_area_speaks_the_awareness_of_the_window_asked_about`: 2560 x 1600 to an aware window, and 1280 x 800
  to an unaware one asked from a per-monitor thread, on this machine at 192 dpi.
- `vst3_view_an_editor_with_nothing_recorded_opens_within_its_monitor` is a real window. An editor as big as the
  monitor sits in a captioned host frame sized from `getSize` with `AdjustWindowRectExForDpi`. The frame fits the
  work area, the editor fills the frame's client area, and `PrintWindow(PW_CLIENTONLY | PW_RENDERFULLCONTENT)` finds
  the editor's red bottom strip in the window's last rows. This holds for Zoom and Reflow. The host's confirmation
  records nothing, and a recorded size opens as it was. `KEEL_TEST_CAPTURE_DIR` keeps the captures as bitmaps.
  `clap_gui_an_editor_with_nothing_recorded_opens_within_its_monitor` covers the same for CLAP.
- Planted faults, each caught:
  - The adapters skip the fit: the frame overflows the work area. Windows clamped the frame, and the capture's last
    rows lost the strip, which is the owner's symptom.
  - A confirmation records its size: the state checks fail in both adapters.
  - The VST3 window opens 10 % taller than it said: the client, containment and strip checks fail.
  - The opening ignores the room, is held to the room alone, or stops one pixel short: the sizing tests fail.
  - The work area is measured in the asking thread's context: the awareness test fails.

## Amendment (2026-11-11): the host's allocation

**Context.** On 2026-10-29 Codex measured, on installed builds, a strip of the host's own window showing beside
three editors: Inside your Head, Matter Resonator and the Electronic Bass Synth Machine
(`Desktop\Codex Projects\Reusable Component Library\docs\PLUGIN_WINDOW_SIZING.md`). The cause was in this
adapter, and it was the decision above taken one step too far: "the editor takes the closest size its policy
allows" was applied to what the host had already done.
- `onSize` fitted the host's rectangle to the policy, sized the editor's window to the fitted size and returned
  success. A host that sent a rectangle the policy would change - a remembered frame, a frame of another
  version's proportions, one below the smallest size - kept its frame and got a smaller or larger window in it.
  At 192 dpi a 2960 x 1800 frame got a 2560 x 1800 window, 400 pixels uncovered, and no request to correct it.
- `attached` never read the frame it was put in. The window was made at the size `getSize` had given, whatever
  size the host had made its frame.
- A host that resized its frame without calling `onSize` was never noticed.
- The fitted size was recorded in the project as if a person had chosen it.

Codex repaired the three products on their pinned adapters (a composed source, then a shared component,
`cardelli.vst_window_coverage`) and asked the framework for the generic change. This is it. CLAP's `set_size` and
`set_parent` had the same shape and take the same rule.

**Decision.** Three sizes are kept apart, and each has one owner.
- **The window is the host's allocation, always.** The rectangle of `onSize` / `set_size`, or the client area of the
  window the host put the editor in (`ui::platform::parentClientArea`), read when the editor is attached and on
  every tick of its window. Whatever the policy would have chosen, the editor's window has exactly those device
  pixels, and `getSize` / `get_size` says so. A Zoom editor is magnified by the smaller axis into it and a Reflow
  or Fixed editor is laid out at it; the rest is painted in the theme's background. Nothing of the host's window
  shows through, and the pointer lands where it looks.
- **The geometry is the allowed size nearest to that**, and only it is ever recorded. A frame somebody dragged,
  through `onSize` or seen to change between two ticks at one scale, records the nearest allowed size. A frame
  found at another size on opening, or after the scale changed, records nothing.
- **The host is asked for the allowed size** when the two differ: through `IPlugFrame::resizeView`, or
  `clap.gui`'s `request_resize` on the host's next main-thread turn. Once for each allocation, at most four
  allocations in a row, and never from inside a request already in flight. A host that follows ends at an
  allowed size; one that refuses or ignores the request keeps an editor that covers its frame.

Also decided:
- A rectangle no window can have - an axis at zero or below, or past 16 384 - is refused before anything
  changes: `kInvalidArgument`, or `false` from `set_size`. The arithmetic is in 64 bits.
- A view that is not attached refuses a size it would not open at, since it has no window to give it to.
- A host that agrees to a request without calling `onSize` gets the window at what its frame now measures, not at
  the size asked for.
- The host may take the view away from inside a request. The view holds itself and the frame across the call.
  A window removed from inside its own tick is kept until the tick returns.
- `setFrame` holds the new frame before it lets go of the old one.

**Rejected.**
- *Refuse the rectangle* (`kResultFalse`, change nothing): honest, and Codex's first candidate. It leaves the
  frame uncovered in any host that ignores the answer, which is the defect the owner saw.
- *Take the frame's size on opening without asking for the editor's own first.* Codex's second candidate reads
  the frame and drops the fit of 2026-10-21. A host told one scale before attaching, whose frame turns out to be
  on a monitor at another, would then get the editor at a zoom it never chose. Here the stale announcement is
  corrected first, as before, and the frame is read after the host's answer.
- *A dependency on the shared component.* It composes a pinned adapter's source for a product's build; the
  framework carries the rule itself, so a product on this revision needs no patch.

**Consequences.**
- A host that constrains through `checkSizeConstraint` / `adjust_size` first sees no difference.
- A product pinned to an earlier revision keeps its own repair. A product that moves to this one drops it, and
  qualifies its own editor as before: this changes no product's binary by itself.
- `onSize` on a Fixed editor with another size used to answer `kResultFalse` and leave the window. Attached, the
  window now covers the frame, the answer is `kResultOk`, and the host is asked for the editor's one size.
- An assumption, shared with the products' repair: the window a host attaches the view to is the editor's alone.
  A host that put its own controls in that same window would have them covered.

**Verification** (MSVC and clang-cl, this machine's one monitor at 192 dpi; each frame is sized BEFORE the editor
is attached, and no test repairs it afterwards).
- `vst3_view_covers_the_frame_the_host_made_before_it_attached`: 31 views, three policies, six frame shapes, and
  hosts that follow, refuse, or have no `IPlugFrame`. Frame, window and `getSize` are one size straight after
  `attached()` and after more ticks; a host is asked once and a refusing one is not asked again; nothing is
  recorded.
- `vst3_view_follows_a_frame_the_host_resizes_without_a_word`: the frame alone, the window alone, and both.
- `vst3_view_takes_the_size_onsize_gives_and_asks_for_the_one_it_allows`: direct `onSize` from hosts that follow,
  refuse, grant another size, or call back in from inside the request; nine impossible rectangles; a host that
  never settles is asked four times.
- `vst3_view_survives_a_host_that_removes_it_inside_a_resize_request`, from `onSize` and from a tick, and
  `vst3_view_keeps_a_frame_set_twice`.
- `vst3_view_paints_and_hears_the_pointer_across_a_frame_its_policy_would_change`: a 1280 x 520 capture of a frame
  the host kept; the layout fills its height, the margin is the theme's background, and a press lands on the
  control under it, at zoom 1 and at 1.25.
- `clap_gui_covers_the_frame_the_host_made_before_parenting` (33 editors) and
  `clap_gui_follows_its_frame_and_takes_the_size_it_is_set`.
- Three existing tests attached editors to frames of another size and never compared the two. They now make
  the frame first, and compare. The opening test of 2026-10-21 asked `<=` of the window against its frame, which
  the defect passes; it asks `==`.

**Planted faults** (2026-11-11, MSVC Guarded; each rule above was put back to what it replaced, or removed, the
tests run, and the source restored and its hash compared). Twenty-six, of which twenty-five were caught:
- VST3, fourteen. The window takes the fitted size and not the allocation (5 of the 12 view tests fail);
  `attached()` does not read the frame (3); a tick does not read it (2); a refused allocation is asked for again
  (1); no bound on asking a host that never settles (the test process dies inside a window callback, exit
  0xC000041D, which is what an unbounded negotiation does); a request made from inside a request (1); `onSize` takes a rectangle past what a window can be
  (1); `getSize` reports what the policy would choose (5); `setFrame` lets go of a frame before holding it (1); a
  frame found on opening is recorded as a choice (1); a silent yes takes the size asked for and not the frame
  measured (1); an `onSize` inside a quiet request is recorded (1); the unattached view takes any size (1).
- **One survived, on every leg and in the AddressSanitizer build as well:** a window removed inside its own tick
  and destroyed at once instead of retired. It was first written down here as a use-after-free that only the
  sanitizer could see; planted in the sanitizer's build, it passed there too. The window's timer handler reads
  nothing of the window after its listener returns, so today the fault does nothing. The retirement is kept
  because that is how one handler happens to be written and not a contract, and because the handler for a
  change of scale, which does go on after its listener, is covered by no test here (NOT VERIFIED, below).
- The platform, one: `parentClientArea` answering nothing fails the opening test of both adapters.
- CLAP, eleven, the same rules by their CLAP names: 2, 2, 1, 1, 1, 1, 2, 1, 1, 1 and 2 of the nine editor tests.
- Two faults did not compile as first planted (an argument left unused is an error here) and proved nothing
  until planted again in a form that does; a fault that fails to build is recorded as that, not as caught.

**NOT VERIFIED.**
- **A real host.** Every host here is a test's. Ableton Live, where the strips were seen, was not driven.
- **A change of scale while attached.** One monitor; the refit and the refused request after a scale change are
  read from the code. So is CLAP's keeping of an editor destroyed from inside that request.
- **Hosts that share the editor's window** (the assumption above).
- **The products.** None is built on this revision.
