# ADR-0059 — A graphics device that goes away: the renderer makes it again, and a window's failed frame is owed

Status: accepted (2026-11-12), the owner's choice of option A in the framework review of 2026-11-11
(docs/reviews/2026-11-11-framework-review.md, section 5, item 2: "build detection, the listener's notice, and
recovery with a software fallback"). It closes that review's one high finding left open (section 3.1) and the two
beside it.
Amends: ADR-0011 (the renderer) and docs/UI_DESIGN.md §4 and §10.

## Context

A graphics device can be taken from a running program. A driver is updated or crashes; a laptop changes adapter;
a remote session connects; the system decides the device hung. From then on every call on it fails, for the life
of the device object. The review found, by reading:

- **Nothing noticed.** No code named `DXGI_ERROR_DEVICE_REMOVED` or asked the device why it had gone. `Present1`,
  `ResizeBuffers` and `Map` were tested with `FAILED()` and turned into one error with no cause.
- **The window dropped the error.** `renderFrame` spent the scene's damage, rendered, and returned false on
  failure with no log, no count and no word to its owner. The scene believed itself painted, so nothing asked for
  another frame: the editor stayed on its last picture until something else damaged it, and then failed again.
  A frame that was drawn and could not be presented counted as a frame.
- **Nothing came back.** Nobody made the device, the swap chain or the atlas textures again, and the three places
  that make a renderer for a person asked for hardware and never tried the software rasteriser.
- **Two error paths left a null behind.** A resize that failed had already released the target's view and
  texture, and the next render cleared through the null view; the coverage texture was created straight into
  the members after its page had been resized, so a failed creation left a null the next frame drew from.

## Options

- **A. The renderer recovers by itself.** It notices the loss, makes a new device and everything on it, and keeps
  every object a caller holds valid. The window treats a failed frame as owed and says so. Owners change nothing.
- **B. The owner recovers.** The window tells its listener; each owner (the VST3 adapter, the CLAP adapter, the
  standalone, every product that makes a renderer) destroys its renderer and its window's target and makes them
  again, and gives the new renderer its glyph rasteriser and its images.
- **C. Notice and report only.**

A was chosen. Everything recovery needs is already in the renderer: the atlases keep their pages in memory (a
texture is a copy of a page), targets are the renderer's own objects, and a product's pictures live in its scene's
image store, which any renderer uploads from. B would put the same forty lines in every owner and a failure mode
in every product that forgot them. C leaves the editor blank.

## Decision

**Noticing.** The renderer asks the device whether it has been removed at the start of every render, resize,
readback and target creation, and reads the result of every `Present1`, `ResizeBuffers` and `Map`: removed,
reset, hung and driver-internal-error each mean the device is gone. The first of these to see it records the
system's code (`Renderer::lastPlatformError`).

**Making it again** (`Renderer::recreateDevice`, which is also public: an owner that knows better than the system
may call it, and tests have no other way to lose a device on purpose).
1. Every live target lets go of its device objects, the swap chain first among them: a window takes one
   flip-model swap chain at a time, and a swap chain keeps its device alive. The renderer keeps a list of its
   live targets for this; the list is shared with each target, so a target that outlives its renderer finds a
   list and not a renderer that has gone.
2. The context is cleared and flushed, then everything made on the device is released, then the device.
3. A device is made: hardware, then the software rasteriser (WARP), for `Backend::Default`; one or the other when
   asked for by name. This is also how a renderer is first made, so a machine on which no hardware device can be
   created now has an editor, drawn in software. `Renderer::backend()` says which is in use.
4. The pipeline, the atlas textures and the instance buffer are made, and both atlas pages are marked to upload
   whole, once: glyph coverage, path masks, the renderer's own images and every store's come back without anybody
   redrawing or re-registering them.
5. Targets are made again lazily, each at its next use, at the size it was last asked to be, and render whole
   once. A caller's `RenderTarget` pointer never changes.

If no device can be made, `render()` fails with `GpuFault::DeviceLost` and tries again no more often than once a
second.

**A target has all of its objects or none.** They are made into locals and handed to the target only when all
exist; a resize that fails leaves the target with none and the size it was asked to be, and every use of a target
with none makes them again or fails cleanly. A size beyond `RendererOptions::maxTargetSide` (16 384, Direct3D
11's own limit) is refused before the device is asked, and the target is left as it was.

**The window.** A frame that could not be drawn or shown is a failed frame. The window puts the scene's damage
back, counts it (`Window::failedFrameCount`), tells its listener once per run of failures
(`WindowListener::onRenderFailed`, with the renderer's error; `onRenderRestored` when frames come back), tries
again four times a second rather than at the frame rate, and draws the frame that finally works whole. A target
that could not be resized is a failed frame too.

## Rejected

- **A device-lost callback the owner must answer** (option B), for the reason above.
- **Retrying every frame.** A window whose frames fail is asked to paint about sixty times a second; building a
  display list and a device each time would turn a dead driver into a busy core.
- **Keeping a target's pixels across a loss.** They were on the device. A target reads back empty until it is
  rendered again, and says so in `recreateDevice`'s contract.

## Consequences

- New, all with defaults, so no owner or product changes: `Renderer::recreateDevice`, `deviceRecoveries`,
  `lastPlatformError`; `GpuFault` and `isDeviceLost`; `RendererOptions::maxTargetSide`;
  `WindowListener::onRenderFailed` and `onRenderRestored`; `Window::failedFrameCount`.
- `Backend::Default` may now give a software renderer. An owner that must have hardware asks for
  `Backend::Direct3D11`.
- A frame that renders and cannot be presented no longer counts in `Window::frameCount`.
- An image made with `Renderer::createImage` survives a loss (the atlas keeps its pixels). A product that kept
  device objects of its own, outside the renderer, would not; none does.

## Verification

Tests, on the software device (`keel/ui/gpu/tests/device_loss_test.cpp`, `keel/ui/platform/tests/window_test.cpp`):
- `gpu_a_device_made_again_draws_what_it_drew_before`: a scene with something of everything the renderer keeps
  on the device (rectangles, a path's mask, a stroke, a gradient ramp, a layer, an image of the renderer's own),
  rendered until nothing is rasterised any more; the device dropped and made again; the same target rendered
  again: 0 of 6 144 pixels differ, with nothing rasterised. The first frame after is whole whatever region is
  asked for; the second may be partial.
- `gpu_a_window_target_is_made_again_for_the_same_window_and_survives_a_resize_that_fails`: a swap chain for the
  same window after the device is made again; presenting what was never rendered since is an error; a size past
  the limit is refused with the target intact.
- **`gpu_a_device_that_is_really_removed_is_noticed_and_made_again`: a real removal.** With the size limit
  lifted, the software device is asked for a 40 000 pixel swap chain. It does not refuse: it is removed, and the
  next present returns `DXGI_ERROR_DEVICE_REMOVED` (0x887A0005). On this machine, with both compilers: frames
  are back at the second attempt, one recovery counted, the system's code recorded, and the picture in a target
  made before the loss is pixel for pixel what it was. The test does not require the device to go (that is the
  device's business); it requires frames back within six attempts and prints what happened.
- `gpu_a_target_may_outlive_its_renderer_and_a_renderer_its_targets`.
- `ui_window_a_frame_that_fails_is_owed_told_of_once_and_tried_again_whole`, against a renderer that fails on
  demand: render, present and resize failures; the damage kept; one notice per run; no attempt before the retry
  time; the recovered frame whole and the one after it partial.

Planted faults: listed with their results in docs/reviews/2026-11-12-review-follow-up.md.

## NOT VERIFIED

- **A hardware device being removed.** The real removal above is of the software device. A driver update, an
  adapter switch and a remote-session change were not caused.
- **The fallback from hardware to software at creation.** No machine here refuses a hardware device.
- **A device that cannot be made again**, and so the once-a-second retry: read from the code.
- **Any host.** No editor was open in a DAW when a device went.
