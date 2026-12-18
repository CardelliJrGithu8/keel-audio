# Keel — UI Design Notes

Status: M6d (2026-09-04): paint layer, Direct3D 11 renderer, text, element tree, Win32 windows, widgets, bindings, the CLAP GUI extension. Gate evaluated in §13. Companion to docs/adr/0011 (the
strategy) and docs/ARCHITECTURE.md §4 (the module catalogue). This file records the decisions
inside the Surface ring, the measurements behind them, and the limits of the current version.
Requirements: R-UI-01…06 (docs/research/01-landscape-and-requirements.md).

## 1. Coordinate spaces and geometry (`ui/paint`)

- **List space** is what elements and widgets draw in: device-independent pixels, y down. A
  `DisplayList` is recorded once and renders at any `scale` (device pixels per list unit), so the
  same list serves a 100 % window and a 175 % one; nothing is re-recorded for a scale change.
- **Device space** is the target's pixels. Pixel (i, j) is the square [i, i + 1) × [j, j + 1); a
  rectangle from 10 to 20 covers pixels 10 to 19 fully, one at 10.5 covers pixel 10 by half.
  The rasteriser and the shaders agree on this convention, which is what makes edges on integer
  coordinates pixel-exact at every scale.
- `Transform` is the 2 × 3 affine map (x, y) → (a x + c y + tx, b x + d y + ty). `t.then(u)`
  applies t first. `Painter::concat` pre-multiplies, so `translate` then `scale` means "scale in
  the local frame, then move it", as in every retained UI toolkit.
- Paths hold verbs and points (move, line, quadratic, cubic, close). Curves are flattened only in
  device space with a tolerance in device pixels (0.1 px in the renderer); the segment count
  comes from the curve's second difference (`dd / (4 n²)` bound), so a circle at 4× has four
  times the segments of the same circle at 1× and never more than it needs.
- Strokes are built as polygons whose non-zero union is the stroke: one quad per segment, a disc
  per round join or cap (the exact Minkowski sum of the polyline with a disc), a wedge per miter
  or bevel join, square caps by extending the end quads. Every polygon is emitted with positive
  orientation so the union rule holds under the accumulation rasteriser.

## 2. Display list and colour

- The `Painter` is concrete and records into a `DisplayList`; the list, not the painter, is the
  boundary a different rasteriser would implement (ADR-0011's Skia fallback). Commands carry a
  transform index and a resolved list-space clip rectangle, so a consumer is stateless. Path data
  is copied into pooled arrays; after the first frame a steady-state recording allocates nothing
  (tested with the guard's allocation counter).
- Layers (`saveLayer`) bracket commands that are composited as a group with an opacity; the
  renderer draws them into a pooled intermediate texture.
- Colours are sRGB with straight alpha in the API and theme files; blending happens in sRGB
  space with premultiplied colour, which is what Skia, Direct2D and CoreGraphics do by default.
  Linear-light blending was rejected for this version because designers' colour values and
  every reference screenshot from other tools assume sRGB blending; it can be added as a render
  option later without touching the display list.
- Gradients (linear, radial, up to 8 stops) are expressed in the shape's own coordinate space and
  transformed with it.

## 3. Coverage rasteriser: the anti-aliasing decision

Options considered for anti-aliased paths (ADR-0011 left "stencil-or-coverage" open):

- **A. GPU stencil-then-cover with multisampling.** Tessellate nothing, count winding in the
  stencil buffer, resolve with 4× or 8× MSAA. Fast for large fills; quality below analytic
  coverage for thin strokes; MSAA resolve differs between GPU vendors, so screenshots are not
  identical across machines; 4× memory traffic at 4K on integrated GPUs.
- **B. Analytic coverage in the fragment shader** (signed-area or Loop–Blinn style). Best quality
  on the GPU, but the general even-odd/non-zero case is complex and every backend needs its own
  implementation.
- **C. Exact-area scanline coverage on the CPU, composited by the GPU.** A shape becomes an
  8-bit mask once, cached in an atlas by content and fractional offset; rectangles use analytic
  edge coverage and rounded rectangles a signed-distance function in the shader, so the common
  widget shapes never touch the rasteriser. Output is identical on every platform and backend
  (the GPU only multiplies and blends). Cost: CPU time per new mask and atlas traffic.

**Decision: C**, with A as the documented fallback for large animated fills should a product
need them. Reasons: R-UI-01 asks for identical output across platforms; the quality of exact-area
coverage exceeds MSAA; the Metal backend becomes a small file (instanced quads and three
textures); the CPU cost is bounded by caching (§4). The rasteriser is a signed-area accumulator
(each edge deposits the area it sweeps in every pixel it crosses; a running sum along a row
gives the winding-weighted coverage; non-zero clamps, even-odd folds). It keeps its accumulation
buffer zero between calls and tracks the touched span per row, so cost is proportional to the
edges plus the mask area. Overlapping contours are exact in the interior and approximate on
shared edge pixels only.

The rasteriser resolves runs (M24): every accumulation cell a sweep writes is marked in a bitmap
per row, and resolving walks the marked cells in order, filling each run between them, where
the running sum is constant, with one memset. A wide filled band therefore costs its edges plus
a memset per row instead of a walk over every column, byte for byte the same coverage.
Measured (Release, MSVC, `keel_ui_paint_bench`, pinned, 2026-09-07): a 64 px circle rasterises
in 2.5 µs; a 48 px knob arc (stroke, round caps) in 8.5 µs; a 3 840-point waveform stroked 2 px
wide over 3 840 × 400 px in 1.07 ms (1.53 ms before M24); a filled 3 840 × 300 px band under a
waveform edge in 0.15 ms; recording 1 000 commands into a display list takes 43 µs with 0
allocations.

A large mask can be resolved as tiles instead (M33, `Rasterizer::rasterizeTiles`, `CoverageTiles`):
the mask's bounds cut into rows of tiles (32 × 32 by default), each row a list of horizontal
segments of whole tiles that are uniform (one coverage value, most often 0 or 255) or mixed. A
band of tile rows is resolved in one walk over its written cells, in order, as the dense resolve
walks them, and only the pixels of the columns a cell lies in are written, into a band buffer; the
coverage byte at every column's start is recorded per row, a column no cell lies in is uniform
when its rows all carry one byte, and its pixels are never written. The result is the dense mask
byte for byte (the paint tests hold the two together over bands, circles, an even-odd ring, a
rectangle on tile boundaries, a thin stroke, a shape inside one tile and a clipped one). Square
tiles are the default because the stored area along a steep edge grows with the tile's width and
along a shallow one with its height; the sides are separate options for shapes that are known.
Measured, the 3 840 × 300 band: the dense resolve 0.14 ms, the tiled one 0.23 ms with 259 456 of 1 152 000 pixels stored (22 %) in 258 segments (the tiled resolve does the dense walk's work plus a
byte of bookkeeping per tile column per row, so the win is not here but in what follows: no
interior copied, packed or uploaded).

## 4. Renderer (`ui/gpu`)

The renderer has a backend-independent core and thin backends.

- **Frame builder.** Walks the display list once and produces: an array of 96-byte instances
  (rect, per-kind extra, clip, colour, gradient, kind, paint kind, ramp row, opacity), a list of
  steps (draw range, begin layer, end layer), gradient ramp rows (256 texels each, up to 256 per
  frame), and the dirty regions of the two atlases. Rectangles become analytic instances,
  rounded rectangles signed-distance instances (uniform scale only; otherwise they go through
  the rasteriser), paths and strokes coverage instances, images atlas quads, layers intermediate
  targets composited with one instance. A large path or stroke (above 512 px) is resolved as
  tiles (M33, §3): its uniform segments become rectangle instances, no mask and no upload (a
  segment below full coverage, rare, scales the instance's opacity), and its mixed segments alone
  go into the transient region, in parts no wider than the page; `FrameStats::interiorRects` and
  `coverageTiles` count them, `RendererOptions::coverageTileWidth` / `coverageTileHeight` size the
  tiles and both at 0 keep the dense masks.
- **Rounded-rectangle strokes** (M19) are signed-distance rings (`CommandKind::StrokeRoundedRect`,
  `ShapeKind::RoundedRectStroke`): the outline of a panel, a button or a circle costs one instance at
  any size, with square outer corners at zero radii under the default miter join and round ones
  for round joins. Gradients, bevel joins and non-uniform transforms take the stroker like any
  path. Before this a panel border at 4K or 200 % was a coverage mask of up to 600 KB that
  overflowed the transient region on every full frame.
- **Coverage atlas.** One 8-bit page whose side follows the render target (M23): the smallest
  doubling of `RendererOptions::coverageAtlasSize` (2 048) whose transient half, side² / 2, holds
  one target's worth of pixels, so 1080p keeps 2 048 and 1440p and 4K take 4 096 (16 MB); a frame
  that still spills the transient half grows the page once more, up to `coverageAtlasMaxSize`
  (4 096 by default; 8 192 for 5K targets or many masks; a maximum equal to the size pins it). A
  resize is a persistent reset that uploads the whole page once; the shader addresses the page by
  texel, so its side is free to change. The upper half is persistent and keyed
  by content hash, transform (linear part and fractional translation), fill rule and stroke
  style; the lower half is transient and reused every frame. A key that misses twice in a row
  is promoted to the persistent half; a key seen once (an animated arc produces a new key every
  frame) stays transient, so animation never churns the cache. Shapes above 512 px in either
  direction are always transient, clipped to the visible area and, since M33, stored as the
  tiles their edges cross (a dense mask is tiled at the page size). Masks
  are rasterised relative to the integer part of the translation, so a shape that moves by whole
  pixels or is drawn again next frame costs one hash lookup and no geometry work. When the
  persistent half is full it is reset (counted in `FrameStats::atlasResets`); a mask that could
  never fit is refused without a reset. A reset in the middle of a frame reuses pixels that the
  instances emitted before it still point at, so the builder then builds the frame again on the
  fresh atlas with further resets refused (`atlasRebuilds`; a mask that still finds no room is
  skipped and counted in `atlasRefusals`): no frame ever draws with stale atlas coordinates
  (M19; before it, such a frame showed other shapes' pixels inside its glyphs). Glyphs that
  cannot touch the clip are skipped before any lookup or rasterisation.
- **Image atlas.** RGBA8 premultiplied page with a replicated one-pixel border per image, so
  bilinear sampling never bleeds a neighbour. The space an image leaves is reclaimed (2026-09-25):
  when an image does not fit and something has been removed since the page was last packed, every
  image is packed again, tallest first, and moved with its border only if all of them and the new
  one fit; a page that empties starts over at once. Until then space was never reclaimed, so an
  editor that released and made pictures would have filled the page for good.
- **Images an editor computes (2026-09-25).** A product that draws a picture it computes - Spectral
  Scrambler's two 256 × 96 spectrograms, regenerated after each render (their KEEL_AUDIT.md §2.1) -
  keeps it in its scene's `ImageStore` (`Scene::images()`, keel/ui/paint/image_store.hpp):
  `create(bitmap)` copies a `keel::image::Image` in `Rgba8`, straight alpha, and returns the
  `ImageId` that `Painter::drawImage` takes; `update(id, bitmap)` replaces the pixels in place, at the
  product's own pace; `release(id)` lets them go. All on the Control thread. The id is good for the
  scene's life, whichever renderer draws it, and the product never learns which one that is. A
  renderer belongs to whoever draws the scene - a plug-in's window (a new one each time the host
  opens the editor again), the standalone app, a test, an editor-shot tool - so the store holds the
  pictures and every renderer mirrors them. `Scene::paint` names the store on the list it records
  (`DisplayList::setImageStore`), and `Renderer::render` brings its image atlas up to date with the
  list's store before it draws anything: an image it has not seen is placed, one whose generation
  moved is written again, a released one - and every image of a store that no longer exists - is
  removed. That happens in `FrameBuilder::build` (`detail::ImageMirror::sync`), the one function
  every backend and every caller of `render` goes through, so nothing that renders a scene can
  forget it: the products' editor-shot tools call `render` directly and draw a scene's pictures with
  no change. A frame in which nothing changed costs a comparison of the store's version.
  - *Ids.* A store's ids have the top bit set (`kStoreImageBit`) and come from one counter for the
    whole process, so no two images share one and an id carried into another scene draws nothing
    there; a list draws a store id only when it names that store and the atlas holds the image. Ids
    below the bit are a renderer's own (`Renderer::createImage`, kept for code that owns its
    renderer), which only that renderer draws; the store's images change only through the store.
  - *Repaint.* An update or a release damages the rectangles where the last paint drew the image -
    the list records each image draw's list-space bounds - so a window renders and presents those
    alone.
  - *Memory.* The store keeps the CPU copy for as long as it holds the image, because a renderer made
    later has nothing else to upload from: 96 KB for a 256 × 96 picture. Every renderer that has
    drawn it keeps a premultiplied copy in its atlas besides.
  - *No room.* The store refuses at once, in the `Result` the product gets back, what no editor's
    renderer could hold: an empty image, another format, or a side above `ImageStore::kMaxSide`
    (2 046, the default 2 048 page less its border). An image that fits alone but finds a renderer's
    atlas full of others draws as nothing there - never as other pixels, since a refused image has
    no atlas coordinates to draw from - is counted in `FrameStats::imageRefusals`, and is reported
    to the store: `ImageStore::status(id)` answers `Capacity` until a renderer places it, and the
    change repaints where the image was drawn, so the product can draw something else in its place.
    The renderer tries again when the image changes or its atlas frees space, not every frame.
- **Shader.** One vertex shader expands six vertices per instance into a quad with one pixel of
  slack; per-instance data rides on flat varyings so the pixel shader reads no buffers. Coverage:
  exact pixel-square overlap for rectangles and clips, signed distance with per-corner radii for
  rounded rectangles, a texel load for masks, bilinear samples for images, layers and ramps.
  Blend state is premultiplied over (ONE, INV_SRC_ALPHA). Moving the instance fields from a
  per-pixel structured-buffer fetch to varyings halved the 4K frame time on the integrated GPU
  (16.2 ms → 7.0 ms).
- **Direct3D 11 backend.** Device (hardware or WARP), one dynamic structured buffer for
  instances, a 32-byte constant buffer per draw (viewport, first instance), three atlas textures
  updated through `UpdateSubresource` boxes, a pool of layer textures by size, flip-model swap
  chains for windows (`FLIP_SEQUENTIAL`, so back buffers keep their contents), a staging copy
  for readback. Shaders are compiled at build time by fxc into byte arrays (no runtime HLSL
  compilation, no d3dcompiler dependency).
- **A device that goes away** (docs/adr/0059). A driver update, an adapter change or a remote
  session takes the device from a running program, and every call on it then fails for good. The
  renderer asks the device at the start of each render and reads the result of each present,
  resize and map; when the device has gone it makes another - hardware, then WARP, under
  `Backend::Default`, which is also how a renderer is first made - with its pipeline, its atlas
  textures and its instance buffer, and uploads both atlas pages whole, once, from the copies it
  keeps. Nothing a caller holds becomes invalid: a target is made again at its next use, at the
  size it was last asked to be, and renders whole once; images, the renderer's own and every
  store's, come back without being registered again. A target has all of its device objects or
  none, so a resize that fails is mended and never read through a null, and a size beyond
  `RendererOptions::maxTargetSide` is refused before the device is asked. While no device can be
  made, `render()` fails with `GpuFault::DeviceLost` and tries again once a second.
- **Partial frames** (M19). `RenderParams::region` names the part of the target to render, in
  list units. The frame builder narrows the root target to it, so every clip meets the region:
  commands outside produce nothing, layers shrink to their part of it, large masks are
  rasterised inside it only, and instances are clipped at its pixel edges (no seam: four
  overlapping partial renders equal one whole render exactly). The backend clears the region
  with `ClearView`, scissors to it and, for a window target, presents it as the swap chain's
  dirty rectangle through `Present1`; DXGI carries the rest of the frame over from the previous
  one (its flip-model presentation contract, checked on the real runtime by a readback test),
  so no per-buffer bookkeeping is needed. A new or resized window target renders whole once,
  a failed present forces the next frame whole, and `FrameStats::region` / `partial` report
  what a frame drew. Pixels outside the region keep what the target held, which is the
  contract an offscreen target gets too.
- Threading: everything on the caller's (UI) thread; a renderer and its targets belong to one
  thread.

## 5. Testing

- The software backend (WARP on Windows) is used by the tests: it is deterministic and always
  available, and the CPU-side coverage makes its output the reference for hardware backends.
- Pixel tests check exact values where the design promises them (integer edges, half-pixel
  edges at 50 %, straight rounded-rectangle edges, mask interiors) and tolerances of a few
  levels where filtering is involved (gradient ramps, layer opacity).
- Reference screenshots live in `keel/ui/gpu/tests/references/`; the scene exercises every
  primitive and is rendered at 1× and 1.5×. Comparison tolerance: no channel differs by more than
  12 and at most 0.5 % of pixels differ by more than 2. Run the test executable with
  `KEEL_UPDATE_REFERENCES=1` to regenerate after an intended change; the actual output is always
  written next to the working directory as `keel_ui_gpu_actual_<name>.png` for inspection.
- Cache behaviour is tested through `FrameStats` (rasterisations per frame, atlas resets, spills,
  the page's side): the sizing rule, a 4K target taking a 4 096 page, six bands as dense masks
  spilling a small page once and then drawing the same pixels from the grown one (M23), and the
  same six bands as tiles (M33) drawing the dense render's pixels from a page pinned at 1 024 with
  less than half the upload and the interior as rectangles.
- Partial renders: inside the region the pixels equal a whole render of the same list and
  outside they are untouched; four overlapping quarters with fractional edges equal one whole
  render at 1× and 1.5×; the frame builder culls and shrinks layers to a region. Ring strokes
  have exact bands, round and square corners and agree with the stroker. A 256-px atlas forced
  to reset in mid-frame renders the same pixels as a roomy one. A hidden window presents two
  partial frames after a whole one and its back buffer reads back whole.
- Images an editor computes (2026-09-25; `ui_scene_*image*` in keel_ui_core_tests, `gpu_*` in
  keel/ui/gpu/tests/image_test.cpp, `ui_image_store_*` in keel_ui_paint_tests,
  `ui_window_a_window_made_again_for_the_same_scene_draws_its_image`): a scene's picture of four
  coloured quadrants is drawn 1:1 and four times as large, rendered offscreen through the software
  backend and read back, and every pixel of the 1:1 copy and the middle of every quadrant of the
  large one must be exactly its quadrant's colour; then updated, drawn by a renderer made after it
  (a reopened window's) with and without a change in between, by two renderers in turn, and
  released. The damage an update makes is the drawn rectangles and nothing else. A hidden window is
  destroyed with its renderer and made again for the same scene, and draws the picture from the
  store; its back buffer is read after one more present, since a present moves rendering on to the
  other buffer. A 256-px image atlas gives a released image's space to one it had refused, moving
  the survivor with its pixels, draws an image no room can hold as the clear colour and says so, and
  frees a destroyed store's images for the next scene's.

## 6. Costs (Release, MSVC, Intel UHD integrated GPU)

| Scene | Frame (render + GPU completion) | Notes |
|---|---|---|
| 4K (3 840 × 2 160), 288 widget cells, 1 729 instances, static (2026-09-04, quiet machine) | 6.9 ms | 0 rasterisations per frame; CPU build and submit 0.15 ms of it |
| Same scene, every knob value animated (2026-09-04) | 11.3 ms | 288 arc masks rasterised per frame; 13.9 to 20.9 ms in two runs of 2026-09-06 with the GPU shared, so an upper bound |
| Same scene, one knob animated, rendered as a region of one cell (M19, 2026-09-06) | 0.62 ms | 7 instances drawn of 1 729 commands, 1 rasterisation: the cost of a turning knob at 4K |
| Same scene, one row of 24 cells as the region (M19) | 2.0 ms | 145 instances, 24 rasterisations |
| 1080p, 72 cells | 1.9 ms | 2.1 ms on 2026-09-06 |
| Editor of 144 knobs at 4K (`ui/widgets` bench): whole static frame / all knobs animated / one knob as the scene's damage (M19) | 2.3 ms / 3.9 ms / 0.26 ms | the one-knob frame is a 64 × 81 px region of 17 instances; whole frames measured 1.5 / 3.2 ms on the quieter machine of 2026-09-04 |

The static 4K frame is fill-bound on the integrated GPU (about 20 million fragment
invocations), which is why a whole frame costs the same however little changed. Since M19 a
window renders and presents the scene's damage rectangle (§4, §10): a knob turning in a 4K
editor costs about a tenth of a whole frame, a meter strip a third. Whole-frame numbers on
this machine vary two-fold between runs when the integrated GPU is shared with other windows;
the region rows were measured in the same runs as the whole frames next to them.

The text area (M37, `ui/widgets` bench, Release): a 200-paragraph text of 20 KB is shaped and wrapped
at 384 px into 401 lines in 2.5 ms; a keystroke into it shapes its own paragraph alone and wraps
the lines again, 0.15 ms for a typed character and its deletion.

An editor's computed pictures (2026-09-25, `ui_gpu_spectrogram_panels_*` in the `ui/gpu` bench):
Spectral Scrambler's two spectrogram panels as its editor lays them out - 928 × 88 dips each in
the 960 × 948 editor, a 256 × 96 grid through 48 colour steps - drawn as the product draws them
now, one rectangle per run of a colour along a row (a synthetic grid of 1 931 and 2 505 runs, the
product having measured 1 900 and 2 527 with a piano note), and as two images. Software backend
(WARP), scale 1, MSVC Release, pinned, the canary at 1.6 ns, 5 to 14 % machine load, two runs:
recording both panels takes 80 to 82 µs as 4 442 rectangles and 0.14 µs as images; a whole frame,
recorded, built, submitted and finished, takes 1.96 ms with nothing in it, 1.99 ms with the images
and 3.54 to 3.57 ms with the rectangles, so the panels themselves fall from about 1.6 ms a frame to
about 0.03. The frame after both pictures change (the heat map applied to two bitmaps,
two updates in place, the frame that uploads them) takes 1.99 ms, against 3.54 ms for the
rectangles' runs rebuilt and drawn. Guarded, the configuration of the product's own figures, gives
83 µs and 0.14 µs to record and 3.58 to 3.67, 1.98 and 1.97 to 1.99 ms a frame. **A software frame
that is waited for lasts a scheduler tick at the default timer resolution**: WARP's wait sleeps on
the system timer, so at 15.6 ms every such frame here measured 15.5 to 15.7 ms, an empty one
included; the frame benchmarks ask for 1 ms while they run. NOT VERIFIED: the product's own editor
drawing images (a framework change does not edit products), and the hardware backend.

## 7. Limits of this version and deferred work

- Clips are rectangles; a rotated or skewed clip uses its bounds. Path clips are deferred.
- Rounded rectangles under non-uniform scale, rotated rectangles and rotated images go through
  the rasteriser (correct, slower); rotated images are drawn as their bounds.
- 256 distinct gradients per frame; beyond that, ramp 0 is reused.
- The coverage atlas resets rather than evicts. The image atlas reclaims what released images leave
  (§4), but it never evicts: every live image of every store a renderer draws must fit its page at
  once, drawn this frame or not. A product with more pictures than it shows releases the ones it has
  stopped showing.
- The frame builder's miss sets allocate (`std::unordered_set`); a fixed-capacity table is a
  later refinement (about 300 allocations per animated 4K frame today).
- Metal backend (M11).
- Large fills as tiles (M33) store and upload the tiles their edges cross alone: the six full-width
  4K bands upload 1.5 MB instead of 6.3 (786 tiles and 397 rectangles instead of six masks), the CPU side of the frame 2.1 ms instead of 2.3 (the build 2.13 against 2.29 ms, the submit 0.12 against 0.47), the whole frame 11.6 against 12.3 ms on the integrated GPU (pinned, 2026-09-07). What remains is the GPU's fill of the same 6.9 M pixels, three quarters of
  them now analytic rectangles, which the integrated GPU is bound by either way, and the tiled
  resolve's bookkeeping on the CPU (§3). A page pinned at 2 048 now holds the six bands without a
  spill (12.1 ms, against 22.7 ms with spills, resets and a rebuilt frame in M23); a frame whose mixed tiles still exceed the transient half spills into the
  persistent half and rebuilds as before.
- Adapter selection is the system default (the integrated GPU on hybrid laptops), which is what
  a plugin window gets from its host.

## 8. Text (`ui/text`)

- **Stack.** FreeType 2.14.3 rasterises, HarfBuzz 14.4.0 shapes; both read the same font bytes
  so glyph indices agree, and both sit behind `FontLibrary`, `GlyphRasterizer` and `TextShaper`
  (ADR-0011: a platform text engine could replace the whole library). FreeType is built with
  Keel's option and module headers (TrueType, CFF, sfnt, auto-hinter, smooth renderer; no zlib,
  png, brotli or resource forks). HarfBuzz is the amalgamated source with no platform bindings.
- **Default face.** Inter 4.1 (SIL OFL) as its variable font, embedded into the binary at build
  time (`scripts/embed_binary.py`, 880 KB); its `wght` axis is the framework's weight parameter.
  Products ship their own faces through `FontLibrary::load`.
- **Rendering decisions.** Light auto-hinting (vertical snapping only) with quarter-pixel
  horizontal positioning: stems land on pixel rows at small sizes while advances and spacing stay
  as designed and identical on every platform, because FreeType is vendored. Unhinted rendering
  is an option (`Hinting::None`). Grayscale coverage only; no subpixel (LCD) rendering, which
  would tie output to the display's subpixel layout. Coverage is blended in sRGB space like every
  other shape; a contrast curve for light-on-dark text is a possible refinement, not needed by the
  reference screenshots.
- **Cache.** One coverage mask per (face, glyph, size quantised to 1/16 px, weight, quarter-pixel
  offset), stored in the persistent atlas half directly (text repeats). Glyph origins snap to
  whole pixels vertically. Glyphs without ink (spaces) are remembered so they never rasterise
  twice. A frame that repeats its text costs no rasterisation (tested).
- **Layout.** `layoutLine` shapes one run (script and direction guessed by HarfBuzz) into a
  `GlyphRun` the Painter draws with any paint. Kerning and ligatures are on by default. Paragraphs
  are wrapped by the widget that shows them (`TextArea`, M37, §11: one shaped run per paragraph,
  split at the spaces between words); bidirectional paragraphs and font fallback for missing glyphs
  are later work; a missing glyph draws the face's .notdef.
- **Gate evidence.** `keel/ui/gpu/tests/references/text_{1x,1.5x,2x}.png`: 11 to 18 px text at
  weights 400 to 600, dark on light and light on dark, at three scales. Legibility at the
  fractional scale is on par with the integer ones; stems are crisp at 13 px.

## 9. Element tree (`ui/core`)

- **Element.** A node owns its children (`std::unique_ptr`), has bounds in its parent's
  coordinates, a `LayoutStyle`, visibility, enabled state, opacity (painted through a layer when
  below 1), an optional child clip, a cursor, focusability and an id for lookup and hot reload.
  Behaviour is a set of virtuals: `measure`, `layoutChildren`, `paint`, `paintOverlay`,
  `hitTest`, `onPointer`, `onKey`, focus, hover, enable and theme hooks, `tick` and `describe`.
  Widgets derive from it; products compose trees. The API is Keel's own; it borrows the concepts
  every retained toolkit shares (a tree, local coordinates, bubbling input) and nothing else.
- **Layout** is a single-line flex model: direction, justification, alignment, gap and padding on
  the container; grow, shrink, basis, fixed and min/max sizes, margins, `alignSelf` and
  absolute positioning on the item. Two phases: `measure` reports a preferred size under
  constraints (content size for containers), `layoutChildren` distributes the actual space
  (grow shares free space, shrink removes overflow weighted by basis, limits freeze items and
  the remainder is redistributed, then justification and alignment place the items). Invisible
  children take no space. Layout runs lazily before a paint and settles in at most four passes.
- **A control's parts are the control (2026-09-20).** `Element::setPointerTransparent(true)` makes a
  node ink rather than a target: the hit test passes through it to its parent, so the hover, the
  hover highlight, the cursor and the tooltip belong to the control and not to the piece under the
  pointer. Its children are still tested — it is not a barrier. Widgets set it on what they own and
  paint (a knob's face and its two readouts, a button's and a toggle's label, a tab's text, a
  dropdown's caption), the same rule as `setPresentational` and for the same reason; it is off by
  default, so anything a product places is a target as before. It exists because it was broken:
  `Knob`'s three children tile the whole knob, so **no** hover ever reached a knob — no tooltip
  anywhere on it, and a highlight in `Knob::paint` that could not light. EARTHQUAKE found the
  tooltip half in their editor, and the highlight came out of measuring it. A widget that adds a
  child which paints over its own area sets the flag, or it will hand its pointer away.
- **Tooltips (M35).** `Element::setTooltip` gives an element a line of text the scene shows near
  the pointer once it has rested there for `Scene::kTooltipDelay` (0.6 s) of frames — the nearest
  tooltip at or above the pointer, so a control's parts that must stay targets (a field and its
  browse button inside a `PathField`) show the control's own sentence, and an element's own text
  wins over its ancestors'. It is a small raised box, the scene's own ink painted after the tree,
  hidden when the hover changes and
  on any press, wheel or key. A pending tooltip makes the scene report `animating()`, so a host
  that frames on demand keeps framing until it shows. The tooltip also names the element for
  semantics when `describe` leaves no name. `Scene::setTooltipsEnabled(false)` turns the lot off —
  a product's help-layer switch: nothing pending shows, anything visible hides at once, and the
  elements keep their strings, so switching back on restores them. Asked for by Bad Memory
  (2026-09-19), which had been setting and clearing every element's text to get the same effect.
  Long text **wraps**: at `metric.tooltipWidth` (300 dip by default), or at what the scene can hold
  when that is narrower, breaking after the last space that fits and mid-word when a word has none,
  so the box is inside the scene by construction rather than by being pushed left. A tooltip with
  more lines than its scene is tall is cut by the box's own clip rather than drawn over the window's
  edge. Until 2026-09-20 every tooltip was one line and the placement only moved the box, never
  narrowed it: Bad Memory measured six of its fifteen off a 749 px window, the longest at 1266 px,
  and the owner reported it. The lesson for anyone writing the test: "the box is inside the scene" is
  satisfied by clamping the box, so the check with teeth is that the **ink** is inside the box.
- **A tooltip for each painted thing (2026-09-25, asked by High Wired Nerves).** An element that
  paints many things of its own - a rack's jacks, dials and cables, a keyboard's keys - overrides
  `Element::tooltipAt(local, out)` and answers with the thing under the point: an id and a text. The
  scene asks on every pointer move over the element, or over a descendant without a tooltip of its
  own (with the point in the element's coordinates), and there a **hover is the thing, not the
  element**: another id hides the tooltip at once and waits the whole delay again; the same id
  changes nothing however the pointer moves inside it, crossing onto a target child that sits on the
  same thing included; an empty text shows nothing and asks for no frames. Answering false, which is
  the default, is not opting in: the element's `tooltip()` and then the nearest one above apply as
  before, so an element that never answers behaves exactly as it did (`item_tooltip_test.cpp` pins
  that too). The text is read when the tooltip shows, and `Element::tooltipChanged()` asks the scene
  to look again under a pointer that has not moved when the things have (a new patch, an octave
  shift). The switch, the wrapping and the placement are every tooltip's. It is a question the scene
  asks rather than an element re-setting its own `tooltip()` per thing for two reasons: that string
  is also the element's name for semantics, which would change with the pointer, and an element does
  not see the moves a child of its consumes. Until it existed High Wired Nerves explained its rack
  and its keys in a help strip reading `RackView::hoverAt`, since the scene re-armed only when the
  hovered element changed and read the text once.
- **A disabled control shows its tooltip (2026-10-07, backlog row 136).** Input passes a disabled
  element by: the hit test skips it and everything it holds, so it is never hovered and a press over
  it goes to what lies beneath. The tooltip is looked for from the element under the pointer with
  disabled ones kept in (`Scene::tooltipHitTest`), so a disabled control can still say what it needs:
  the preset browser's Load, Rename, Retag, Delete and Export could not explain themselves until a
  user preset was selected, which is exactly when a person needs to ask. Moving onto another element
  under the same hovered one is another hover for the tooltip, as moving onto another enabled child
  always was. Hover itself, the cursor and the pointer's events are unchanged.
- **Dropped files (M38).** A drag carrying files from outside the application reaches the scene as
  a `DropEvent` with three kinds: Over, Leave and Drop. An Over goes to the element under the
  pointer and bubbles until one returns true from `onDrop`; that element is the scene's drop
  target, reports `dropHovered()` so it can paint its invitation, and is the only one told when
  the drag leaves or is let go. Moving to another taker leaves the first. The target stops being
  one before it hears the Drop, so whatever the drop does to the tree cannot leave a dangling
  target behind; a target that is detached, or a pointer the platform cancels, clears it too. A
  drag is not a press: it never focuses, captures or hovers, and it does not move the anchor the
  tooltip would use. The paths live only for the call, and they are untrusted input
  (docs/ARCHITECTURE.md): what a path names is the receiver's business to check, and the preset
  browser checks it by decoding the file rather than by trusting its extension.
- **File dialogs (M38).** A product that needs a path asks the scene, which asks its host:
  `Scene::chooseFiles` takes a `FileDialogRequest` (open one file or several, save a file, choose
  a folder; a title, a starting directory, a suggested name, type filters) and a callback that
  runs on the UI thread on a later turn of the host's event loop, never inside the call. That is
  what makes it safe to open a dialog straight from a button: the press has finished routing by
  the time the modal loop starts. The overload that takes the asking element drops the callback
  if that element leaves the scene first, so a widget may capture itself; a destroyed scene drops
  every pending callback. `Scene::fileDialogsAvailable` says whether the host has dialogs at all,
  and a product disables what it cannot offer rather than opening nothing.
- **Dragging files out (2026-09-23, asked by Bad Memory to put a rendered file into Live).** An
  element whose own press holds the pointer, and has decided the press has travelled far enough to
  be a drag, calls `Scene::dragFiles(asker, paths, done)`; the scene hands it to its host
  (`SceneHost::requestFileDrag`), which offers the files as a copy. `done` hears
  `FileDragOutcome::Dropped` or `Cancelled` on a later turn of the event loop, never inside the
  call, and not at all if the element has left the scene. By then the press is over whether the
  drag started or the person had already let go - the element hears `PointerKind::Cancel` first -
  so a release still to come is never a click. One drag at a time; no press, no paths or a host that cannot drag
  (`fileDragsAvailable`) is a refusal. While its own files are in the air the scene takes no drop:
  released over the window they came from, they are almost always a slip, and taking them would hand
  a product its own render back as a new sample. A host that goes away without reporting the end
  takes the pending drag with it, so the scene does not refuse drops for good.
- **Reveal (M36).** When an element takes the focus the scene calls `revealDescendant` on every
  ancestor, nearest first, so a scrolling container brings the focus into view; the default does
  nothing.
- **Damage.** `requestPaint` unions an element's scene rectangle into the scene's damage,
  outset by the damage slack (the theme's focus ring plus two, at least four dips), so ink an
  element paints just outside its bounds (a focus ring, a glyph's overhang) is repainted with
  it; elements keep their ink within that distance. A layout pass damages everything. The
  scene still records the whole tree into the display list each frame (recording is cheap:
  50 µs per thousand commands) and reports the damage; the window renders and presents only
  that rectangle (§10). The host is asked for a frame once per dirty period, so a scene that
  does not change costs nothing.
- **Images (2026-09-25).** `Scene::images()` is the store the pictures an element computes live in
  (§4, "Images an editor computes"): an element reaches it through `scene()` once attached, draws
  an id with `Painter::drawImage`, and updates it when it has new pixels; the scene repaints where
  the image was drawn, and every renderer that draws the scene uploads it.
- **Input.** Pointer events carry scene and local coordinates. Move events hit-test from the
  top-most child down (later siblings are on top), update hover with Enter/Leave and cursor
  changes, and bubble from the hit element to its ancestors until one consumes them. A consumed
  Down captures its element: later moves and the Up go to it regardless of position, and hover
  is frozen until release.

  **AN ELEMENT THAT HIT TESTS INSIDE A CLIPPING ANCESTOR MUST CLIP ITSELF: capture deliberately
  bypasses the scene's clip.** `hitTest` refuses a point outside a `clipsChildren()` ancestor, but a
  captured element never goes through `hitTest` again — that is exactly what lets a drag survive the
  pointer leaving the element, and it means the element's own positional lookups are handed points
  its ancestors would have rejected, only while a drag is in progress. `Menu::itemAt` returns
  `nullopt` outside its own bounds for this reason, and the test that holds it there releases BESIDE
  the menu rather than below it: `itemAt` walks rows by y, so a point below the last row falls out of
  the loop whether anything clipped it or not, and a test that released below passed with the clip
  deleted. High Wired Nerves found the shape in a product (their D-076): a rack inside a `ScrollView`
  whose socket lookup had no clip of its own connected a jack that was scrolled out of sight, and
  every layer beneath it behaved correctly on the way to playing a cable nobody had drawn. Their
  `visibleBounds()` — walk parents, intersect the local bounds of each `clipsChildren()` ancestor —
  is four lines, and is a promotion candidate once a second product needs it. A press focuses the nearest focusable element or blurs; Tab and
  Shift+Tab walk focusable elements in tree order. Disabled elements are neither hit nor fed.
  The root is an ordinary element, so empty space is "hovering the root". Text travels through
  the scene's clipboard (M18): `setClipboardText` / `clipboardText` forward to the host's
  `writeClipboardText` / `readClipboardText` and keep the scene's own copy for hosts without one,
  so copy and paste work in a headless scene and in tests.
- **The wheel latch (2026-09-25, asked for by Spectral Scrambler).** A wheel notch goes to the element
  under the pointer and bubbles until one takes it, like any pointer event. When the one that takes it
  is a scroll container that has opted in (`Element::setLatchesWheel(true)`), the wheel latches to it:
  the notches that follow are offered to it first and then to its ancestors, whatever the scroll has
  brought under the pointer. So a knob or a `Dropdown` that a scroll carries under a resting pointer
  does not take the next notch and change value. `Dropdown` is `final`, so no product could have held
  its wheel back itself; the scene does it for every control. The latch holds while all of these do:
  - each notch comes within `Scene::kWheelLatchSeconds` (0.5 s, the product prototype's figure) of
    the last notch the container took;
  - the pointer stays within `kWheelLatchSlop` (4 dips) of where the scroll began, whether a Move
    or the notch itself says where it is (a posted wheel arrives with no Move before it);
  - no press, leave or cancel comes between;
  - the container is still in the scene, visible, enabled, under the pointer, and inside the open
    modal scope if there is one.

  While it holds, a notch that nothing on the way up takes goes nowhere, never down to what the scroll
  brought. An ancestor that takes one and latches too takes the latch over (an inner view that
  scrolls down only hands a tilt to the outer view that scrolls across); one that does not latch ends
  it. A notch during a press goes to the element holding the press and neither uses nor sets the
  latch. The times are the events' own, so a test that leaves every `PointerEvent::time` at zero keeps
  a latch until the pointer moves. Nothing latches unless it opts in, `ScrollView` included, so the
  views that existed before (High Wired Nerves' rack, the standalone app's settings sheet) behave as
  they did. `Scene::wheelLatch()` names the container holding the wheel.
- **Child clip (2026-09-25).** `clipsChildren()` clips to `Element::childClip()`, the local bounds unless
  an element narrows it. It decides what of the children paints, where the pointer and a screen
  reader's hit test reach them, and what the semantic tree marks on screen. A two-axis `ScrollView`
  narrows it to its viewport, which is what keeps its gutters its own: nothing it scrolls is drawn or
  pressed under a bar, and a point in a gutter lands on the view itself. A product's walk up the
  clipping ancestors (the `visibleBounds()` in the Input bullet above) should intersect `childClip()`
  rather than `localBounds()`.
- **Animation.** Elements register with `setAnimating`; `Scene::frame(now)` ticks them with the
  elapsed time and reports whether a paint is needed. `Tween` (with linear, cubic and overshoot
  easing) is the building block; an element that stops animating deregisters itself.
- **Theme.** Colours, metrics and font roles by hashed token (`themeKey("color.surface")`,
  computed at compile time); `Theme::mergeJson` loads a file through the state JSON codec and
  validates every token before applying any. Changing the theme notifies every element.
- **Semantics (M42, docs/adr/0023-accessibility-model.md).** `describe` fills a `SemanticNode` (role,
  name, value, range, state, and the verbs the element will take); the scene collects them in tree
  order with parent indices, skipping purely visual elements. Beside the tree there is a
  `SemanticSurface`, which is what a platform bridge actually holds:
  - **Names (M44).** `Element::setAccessibleName` is the product's own word for a thing and beats both
    what a control says about itself and the tooltip. It exists because the alternative was worse than
    silence: `Panel`, `Meter`, `ListView`, `ScrollView` and `Tabs` used to take their name from
    `Element::id()`, so a screen reader read developer keys aloud. A `Panel` now earns a place in the
    tree by being named rather than by having an id, which is what turns a column of controls into the
    group its heading names; an empty `Label` reports no role, so a status line with nothing to say is
    silent rather than a stop.
  - **Identity.** Every element that joins a scene is minted a `SemanticId` — a slot and a generation
    in one 64-bit word. The slot is reused, the generation never is, so an identity whose element died
    resolves to nothing for the rest of the session rather than to whatever took its place. A bridge
    keys its provider objects on this and never on an `Element*`.
  - **Verbs.** `SemanticSurface::perform(id, request)` asks the element behind an identity to be
    invoked, toggled, set, stepped, selected, expanded, collapsed, dismissed, revealed or focused. The
    surface gates first — alive, effectively visible and enabled, inside the innermost modal scope —
    and Focus and Reveal it answers itself. `RangeControl::perform` is `final` and holds its own
    gesture bracket, so a screen reader's value edit produces the same begin/change/end a host records
    for a mouse drag; a test asserts the two are identical.
  - **Change.** Elements call `semanticChanged(kind)` where they already call `requestPaint()`. Events
    are typed, coalesced on (kind, id, item and the container's item epoch), and delivered by `Scene::frame()` at the end of a frame,
    never mid-mutation. With nobody listening the cost is one increment. A `Meter` reports nothing: it
    changes every frame and is read on demand.
  - **Items.** A `ListView`'s rows and a `Menu`'s entries are data, not elements, so they reach an
    assistive technology as an item axis (`itemCount`, `describeItem`, `itemAtPoint`). A 1000-preset
    list is one node with a thousand items, and a bridge fetches only the rows the reader visits; the
    node's `itemEpoch` moves when the rows are replaced, so a reader parked on a row knows when it is
    no longer the same row.
  - **Modality.** `Element::setFocusScope(FocusScope::Modal)` — set by `Popup` and `PresetBrowser` —
    confines Tab, `setFocus` and every verb to the innermost open scope - but for Collapse sent to the
    element the scope was opened for (`Popup::openFor`, `Scene::setModalCollapseOpener`), which closes
    it - and marks the tree `modal`,
    `inert` and (on the scope's own ancestors) neither. Before M42 the pointer was contained and the
    keyboard was not.
  - **Pointing.** `SemanticSurface::hitTest` answers a scene point with a node and an item index. It
    agrees with the tree by construction — it climbs to the nearest ancestor with a role, exactly as
    the collection re-parents a role-less element's children — and differs from the pointer's own hit
    test in one deliberate way: it reports **disabled** controls, because a screen reader must be able
    to say why pressing something does nothing.

  A range control tells the platform the range the person is shown: `setPlainRange` carries the
  parameter's own minimum and maximum and the conversions between those and the normalized position,
  which `ParameterBinder` fills in from the mapping, so a filter reads 3000 out of 20 to 20000 rather
  than 0.5 out of 0 to 1, the step is measured where the control stands, and a value set in those
  units lands through the curve. A control nobody told about units reads as it always did.

  Measured on a 4K editor of 144 knobs and 48 meters: 624 nodes, ~49 µs per full rebuild, zero
  allocations when the output tree is reused (`ui_widgets_editor_4k_semantics`). The Windows UI
  Automation bridge (M43) and an NSAccessibility one later are translations of this model, and need no
  module edge beyond `ui/core`.

## 10. Windows (`ui/platform`)

- **Win32.** One window class **per loaded module**, named `KeelWindow.<module handle>` and registered
  against that module's own `hInstance`; the instance pointer lives in the window's user data. Per
  module, not per process: Keel links statically, so a host that has loaded several Keel plug-ins holds
  several copies of this code, and a window class belongs to the pair (name, `hInstance`). One name
  against the host executable's instance would leave them sharing a single registration - the first to
  register wins, the rest fail silently with `ERROR_CLASS_ALREADY_EXISTS`, and their windows then run
  the first bundle's window procedure, which becomes freed memory as soon as the host unloads it.
  Measured on 2026-09-17 with `keel-vst3-editor-probe`: two bundles in one process, the second's window
  procedure in the first's module, and a fatal callback exception when the first was unloaded
  (docs/hosts/README.md). The base address in the name is unique only among modules loaded at the same
  time: Windows does not unregister a DLL's classes when it unloads it, and a module loaded later can be
  given the freed base and find the old class under its own name, its procedure pointing into the new
  module's unrelated code, so the module's first registration checks the class by its window procedure
  and replaces one that runs anything else (measured with test DLLs on 2026-09-24, probe in
  docs/reviews/2026-09-24-window-class/; NOT VERIFIED in a real host, which cannot be made to reuse a
  base). Top-level
  windows (decorated or not, resizable or not) and embedded child windows for host editors share
  the same code. The creating thread's DPI awareness context is set to per-monitor v2 for
  windows Keel owns and to the parent's context for children, and left that way: mixing
  contexts within one thread virtualises coordinates inconsistently (found by the tests running
  in a DPI-unaware executable at 200 %). `WM_DPICHANGED` moves the window to the suggested
  rectangle and rescales the scene; an embedded window hears of a new monitor scale through
  `WM_DPICHANGED_AFTERPARENT`, takes the scale without resizing the parent it does not own, and tells
  its listener, which asks the plug-in host for the size that keeps the layout.
- **What the person asks of every application (2026-10-02, docs/VISUAL_SYSTEM.md §15).** A window
  puts the system's preferences on its scene (`Scene::systemPreferences`, for now Windows' high
  contrast) when it is made, on `WM_SETTINGCHANGE`, `WM_SYSCOLORCHANGE` and `WM_THEMECHANGED`, and at
  every tick, which is all an embedded window can count on: those messages reach it only if its host
  passes them on. An editor's appearance follows them.
- **Sizes (M64, docs/adr/0047-resizable-editors.md).** A window keeps its client area in device
  pixels; `size()` is that area in device-independent pixels at the monitor's scale, and
  `setPixelSize` takes the exact pixels a plug-in host negotiates. With `WindowOptions::contentSize`
  the scene keeps that size and the window magnifies it into the client area by the smaller of the
  two axis ratios: `scale()` is the monitor's scale times that zoom, and pointer, drop and
  accessibility coordinates are divided by it, so the scene never learns it is magnified. A top-level
  window takes a minimum and a maximum size (`WM_GETMINMAXINFO`) and an aspect ratio held while the
  person drags (`WM_SIZING`: a side edge sets the width, the top or bottom edge the height, a corner
  the width); such a window, or one that zooms, has no maximize button. A resize repaints the whole
  window, because a new zoom changes what every pixel shows without damaging anything the scene knows.
- **Frames** are invalidation-driven: the scene asks its host for a frame, the window
  invalidates itself, `WM_PAINT` advances the clock, paints only when the scene needs it and
  presents with vsync; an animating scene invalidates again, so the swap chain paces animation
  at the display rate and an idle scene costs nothing. Since M19 a frame renders and presents
  the scene's damage rectangle only (§4, partial frames): a turning knob or a meter costs its
  own pixels, not a 4K frame; the first frame and every frame after a resize are whole.
  `KEEL_UI_FRAMES=full` in the environment renders whole frames (support), `KEEL_UI_STATS=1`
  prints one line per frame (region, instances, rasterisations, atlas resets, present result).
  `Window::renderTarget()` hands the swap chain target to tests and screenshots. No quit
  message is ever posted: plugin hosts own their loops, `runUntilClosed` serves standalone use.
- **A frame that fails** (docs/adr/0059). A frame that could not be drawn or shown is owed: the
  window puts the scene's damage back, counts it (`failedFrameCount`), tells its listener once per
  run of failures (`onRenderFailed`, with the renderer's error, and `onRenderRestored`), tries
  again four times a second rather than at the frame rate, and draws the frame that works whole.
  A frame that was drawn and could not be presented is a failed frame, and so is a target that
  could not be resized. Until 2026-11-12 the error was dropped and the editor stayed on its last
  picture.
- **Input.** Mouse messages map to pointer events in device-independent pixels with the button
  mask and modifiers; capture is taken on the first press and released with the last; leave is
  tracked; wheel deltas arrive in steps. A wheel's Shift and Ctrl come from the message's own key
  flags (`GET_KEYSTATE_WPARAM`), since a posted wheel carries them nowhere else; its Alt, which has
  no flag, comes from the keyboard state (2026-09-25). Keys map to `Key` codes; `WM_CHAR` becomes UTF-8 text
  events with surrogate pairs joined and control characters dropped. `WM_GETDLGCODE` claims
  every key so that host dialogs do not steal Tab and arrows; a click in an embedded window takes
  keyboard focus.
- **Accessibility (M43, docs/adr/0023-accessibility-model.md).** `WM_GETOBJECT` with `UiaRootObjectId`
  hands a UI Automation client the root of a provider tree over the scene's `SemanticSurface`
  (`src/windows/win32_accessibility.cpp`). One provider class serves every node and every item across
  `IRawElementProviderSimple`, `Fragment`, `FragmentRoot` and the seven pattern interfaces the model's
  verbs map onto; a runtime id is the identity the model already guarantees, so a screen reader's
  cursor survives everything the tree does; events are raised from the surface's own change queue; and
  teardown disconnects the tree, because UI Automation caches a window's providers and would otherwise
  serve a client a dead one. The provider declares `ProviderOptions_UseComThreading` and refuses a call
  arriving off the owning thread rather than racing the scene, which costs nothing on the
  single-threaded apartment a window establishes. It sees nothing of `ui/widgets` — the layering check
  forbids it — so a new widget needs no change here at all.
- **File dialogs and dropped files (M38).** The window implements the scene's two file hooks. A
  dialog is the shell's Common Item Dialog (`IFileOpenDialog`, `IFileSaveDialog`) and a drop is an
  OLE drop target registered on the window, which reads the dragged list as `CF_HDROP` and
  answers the desktop with a copy effect exactly when the scene took the drag. Three decisions
  are worth naming. The request is posted to the window and shown from that message, so the
  dialog's own modal loop never starts inside scene routing. The dialog is owned by
  `GetAncestor(hwnd, GA_ROOT)`, because a plugin editor is a child window and a child owner
  leaves the host's window live behind the dialog. And both services need the window's thread to
  be in a single-threaded apartment: the window asks for one when it is created, but a library
  that got there first wins, and then the window reports no dialogs and takes no drops rather
  than half-working. An application calls `platform::prepareThread()` before it starts anything
  else so that its own audio backend does not claim the thread first; a plugin does not, because
  the host owns its thread. A window that is destroyed while a dialog is up answers nobody.
- **Dragging files out.** The window's drag carries an `IDataObject` offering the paths as
  `CF_HDROP` - a wide `DROPFILES` list, the shape Explorer hands every program it drags files into -
  and an `IDropSource` that cancels on Escape and drops when the button is let go; `DoDragDrop` runs
  with `DROPEFFECT_COPY` only. A path that names nothing is refused before anything starts. The
  request is posted like a dialog's, and a posted message is handed out before input, so by the time
  it arrives a quick flick can have let go with its release still queued; a drag started then would
  drop at once wherever the pointer was. So the window starts the drag only while the press that
  asked goes on: no `WM_LBUTTONUP` waiting in its queue (the primary button's release, swapped or
  not - which also stops a second, new press from carrying the first one's files), and the drag
  button physically held (`GetAsyncKeyState`, the right button when the buttons are swapped). Either
  way the scene's pointer is cancelled before `done` runs. `DoDragDrop` takes the mouse, which
  reaches the window as `WM_CAPTURECHANGED`, and keeps the button's release to itself, so the window
  lets go of the pointer and any capture it still holds when the drag ends. There is no drag image:
  the pointer alone shows the drag. Tests replace both the button probe and the drag itself with
  stand-ins, so that a person using this machine while tests run - or a guard that regresses - can
  never start a real drag of a test's files. **NOT VERIFIED:** a drag into
  another program. What is proven here is the data object read back by Keel's own drop target, paths
  with spaces and an accent intact, and the source's decisions; a real drag needs a person with a
  mouse, and whether Live 12 takes a drag from a plug-in's child window is recorded as unknown until a
  run in Live settles it.
- Cocoa and Metal need a Mac (M11).

## 11. Widgets (`ui/widgets`)

- `Label` shapes its text once per text, font role or theme change and draws the cached glyph
  run; measurement comes from the run's advance and the face's metrics. `Panel` is a themed
  container (surface colour, border, radius). `Button` and `Toggle` activate from a press that
  ends inside them, from Space and Enter when focused, and expose Button/Toggle semantics; the
  toggle's thumb slides through a `Tween`.
- `RangeControl` is the base of `Knob` and `Slider`: a normalized value, a default (double
  click and Delete reset to it), an optional step count for stepped parameters, a pluggable
  formatter, and callbacks with gesture brackets: begin, change, end. Vertical drag (with a
  half-weight horizontal component for knobs), Shift for fine control, wheel, arrow keys,
  Page keys, Home and End. Sliders jump to the pressed point and then drag relatively.
  Pressing or releasing Shift during a drag re-anchors it where the pointer last was, so only the
  travel after the change takes the new factor and the value never jumps. A pointer drag owns
  the control's edits while it lasts: a value key or a wheel notch is consumed and changes
  nothing, as an assistive technology's edit is refused, so the drag's one gesture bracket stays
  whole. Keys that are not value keys, Tab and Escape among them, still reach the scene.
  On a stepped control the arrows move one position, Page moves ten steps rounded to whole
  positions but never fewer than one, and a wheel notch moves its step rounded the same way,
  again at least one; fractions of a notch from a precision touchpad add up across events until
  the wheel turns back or something else moves the value, and Shift changes nothing. A key or
  notch that moves nothing sends no gesture, as an assistive technology's edit does not.
  `setOrigin` sets where the knob's value arc and the slider's fill start (0, the bottom of the
  range, by default; 0.5 for a bipolar value): the arc or fill runs from the origin to the value
  either way round, and at the origin nothing is drawn. The origin changes only the arc or fill;
  the pointer, the thumb, the value mapping, the default and every edit are the same. The matrix
  panel's depth slider (-1..+1) uses 0.5, so zero depth shows no fill; its double-click default
  stays +50 %. Products opt in per control.
- `Meter` shows peak levels per channel in decibels with a fall-back rate and a peak hold,
  computed on the UI thread from whatever the audio side last published; it animates only
  while a level is above the floor.
- **Depth (2026-09-19).** `metric.depth` is one number for the whole look: 0, the default, paints
  what every editor painted before it existed; 1 is fully dimensional; between dials it. `Knob`
  gains a cast shadow, a face lit from the top left and shaded opposite, a bevelled rim in place of
  its flat border, a bloom on the lit side and an indicator that reads as a groove cut into the
  face — a lip catching the light along its far edge, the line itself in the text colour. (It was
  first drawn darker than the text with depth; in the dark theme that measured as little as 1.29:1
  against the lit face around 35 %, where the pointer lines up with the light, so on 2026-09-24 it
  went back to the text colour, and a test holds it at 3:1 or better against the face beside it
  at every value in steps of 5 %, at 48 and 76 dips; the worst it measures is 4.16:1. Where the
  pointer crosses the bloom's brightest core the margin is thinner. COLLISION measured its shipped
  panel on 2026-09-24 (76 dips, depth 1, dark theme, rendered at 3x): 7.92 to 7.98:1 against the
  face's median at the pointer's radius, and 2.82 to 3.56:1 against the single brightest bloom pixel
  within 40 degrees of the pointer. That worst-pixel reading is below 3:1 and stricter than the
  test; the framework has not repeated it. The pointer stays as it is, because the value arc also
  carries the value and the pointer reads against the face around it, not one pixel. More bloom, or
  a brighter light in a theme, needs the brightest-pixel case measured first.)
  `Toggle`
  cuts its track in and raises its thumb out of it. `Meter` cuts its troughs in. The shading colours
  are tokens (`color.shadow`, `color.bevelLight`, `color.bevelDark`, `color.specular`), so a product
  restyles the depth rather than only switching it, and a theme file can set the metric with no
  rebuild. One light direction for the whole set, from the top left: a control lit differently from
  its neighbour reads as a mistake rather than a choice.

  The owner looked at the first pass and asked for it heavier, "more bloom and bevel" (2026-09-19):
  the specular alpha and the bevel's two sides were raised, the rim widened and the bloom's core
  filled out, in both themes. The cast shadow was left where it was on the dark theme, because there
  is nothing there for it to fall on, which is why those were the two dials to reach for.

  The switch is a theme metric rather than a per-widget style because a knob with depth beside a
  flat switch is the mistake worth preventing — the choice belongs to the look. Two reference
  renders pin it, dark and light, beside the three at depth zero which must not move; the cast
  shadow does most of its work on the light theme, where there is something to fall on, and the
  dark theme's depth comes mostly from the face and the bevel. Asked for by Bad Memory on the
  owner's behalf so that every product gets it rather than one building a local knob.
- **Track outline (2026-09-30).** `metric.trackOutline` draws a line of that width, in the border
  colour, around a knob's arc and a slider's track; 0, the default, draws none. It is for a theme
  whose tracks cannot stand apart from the panel they lie on. A high-contrast theme holds both deep
  under words, and without the line the arc and the track vanished at 1.0:1 (docs/VISUAL_SYSTEM.md
  §11). The line goes under the arc and round the slider's track, so each keeps its width. Since
  2026-10-02 it also outlines each of a meter's bars, Keel's own and a look's, inside the bar so the
  gap between channels stays bare (§15).
- `TextField` (M18) edits one line of UTF-8: a caret and a selection on code point boundaries,
  typed text and the editing keys (word jumps and deletions with the shortcut modifier, Home,
  End, Shift selection, Ctrl+A), pointer placement, drag selection and double-click word
  selection, cut, copy and paste through the scene's clipboard, a placeholder, a length limit
  in code points, Enter to submit and Escape to revert (left to the ancestors when there is
  nothing to revert). The text scrolls to keep the caret in view; the caret blinks while
  focused. Caret positions come from the shaper's clusters, so ligatures and combining marks
  stay whole; the layout is left-to-right.
- `TextArea` (M37) edits paragraphs: the text between line breaks is shaped once per paragraph
  and wrapped at the box's width on the spaces between words (a word wider than the box breaks
  inside it, a space that overflows hangs off the line), or left unwrapped and scrolled sideways;
  an edit shapes the paragraphs it touches again and moves the rest, whose glyph clusters are
  relative to their paragraph (the costs are in §6). The caret and the selection span lines: Up,
  Down and the Page keys keep a goal column, Home and End work on the visual line (on the text
  with the shortcut modifier), and at a soft wrap the caret shows on the upper line after End or a
  press beyond its last character and on the lower one otherwise. Enter breaks the line,
  Ctrl+Enter submits, Tab and Escape are left to the ancestors. The editor keeps its own history:
  consecutively typed characters and consecutive single deletions undo as one (Ctrl+Z; Ctrl+Y or
  Ctrl+Shift+Z redo); a product's document undo is M40's. A read-only editor still places the
  caret, selects and copies. The wheel, a scrollbar thumb and its track scroll the lines and the
  caret's moves keep it in view. Pasted text is normalised: Windows and old Mac line endings
  become '\n', a tab four spaces, other control characters are dropped. Its semantics are a text
  field's.
- `PathField` (M38) is one file a product needs from the user: the path it has now, drawn from
  the tail so the name survives a box too narrow for it, and a button that asks the scene for a
  native dialog. Files dragged onto it are taken as well when they match its filters, and the box
  lights up while they would be; both ways of naming a file end in the same callback. Where the
  host has no dialogs the button is disabled and dropping still works.
- `ListView` (M18) is a vertical list of rows the list paints itself, so a thousand presets
  cost nothing until they scroll into view: section headers, a muted detail at the right, one
  selection, hover, arrows and Page keys that skip headers, Home and End, type-ahead by first
  letter, Enter or a double click to activate, wheel and scrollbar scrolling. Selection changes
  and activations are callbacks; a programmatic selection is silent.
- `Popup` (M35, `Sheet` in M31) covers its parent's whole box while open and holds one panel: dropped
  below an anchor rectangle (above it when there is no room, kept inside the box) or centred without
  one; transparent by default, or painting the theme's scrim (`Sheet` is a popup with the scrim,
  centred, sized by its owner). Nothing under it reacts while it is open, a press beside the panel or
  Escape closes it and the owner hears about it once; the focus moves in when it opens and out when
  it closes, so Escape reaches it wherever the focus was. Menus, dropdown lists and the MSEG editor
  live in popups; the preset browser predates them and keeps its own scrim.
- `Menu` (M35) is a column of items with separators, disabled and checked items and a detail at the
  right (a shortcut): the pointer highlights the item under it, the arrow keys move the highlight
  skipping separators and disabled items and wrapping, a release inside an item or Enter activates
  it, Escape reports a dismissal. It paints its rows alone and sits inside a popup's panel. Given
  less height than its rows - a popup clamps its panel to the window - it scrolls as `ListView`
  does (since 2026-09-27; until then a list taller than its window painted its last rows outside the
  panel, where they could be neither seen nor chosen, found by High Wired Nerves' 27-role dropdown):
  the wheel moves it three rows a notch, a highlight set from the keys or by the owner scrolls into
  view, a new list's highlight once it is laid out so a Dropdown opens on its choice, and a thin bar
  at the right shows where the view is. A list that fits lets the wheel through. The pointer's
  highlight never scrolls it, because a row half in view under the pointer, brought into view, would
  put another row under the pointer and that one another; a test hovers the cut row and holds the
  view still, and fails when the pointer is allowed to scroll. Every row stays an item for an
  assistive technology, scrolled out of view or not.
- `Dropdown` (M35) chooses one option from a list: the control shows the choice with a chevron under
  an optional title; a press, Space or Enter opens the options as a Menu in a Popup under the scene
  root (created once, then shown and hidden; the choice checked and highlighted), the arrow keys and
  the wheel change the choice without opening; a user's choice fires the callback, `setSelected` is
  silent. Its semantics are a combo box.
- `ScrollView` (M36; the second axis 2026-09-25) is a scroll container over one content column. By
  default it scrolls down only, as it always has: the content is measured at its natural height under
  the view's width and moved by the wheel, by a scrollbar thumb drawn over the view's right edge, by
  the track (a page) or by the keys (Page Up and Down, Home and End from a focused descendant, the
  arrows when the view itself is focused); a descendant that takes the focus is scrolled into view.
  That default is pinned to the channel by `references/scroll_view_vertical_2x.png`, taken from the
  code before the second axis existed.

  `setHorizontalScrolling(true)` adds the second axis (Spectral Scrambler's ask, its KEEL_AUDIT.md
  2.8):
  - The content is laid out at its natural size or the viewport's, whichever is larger on each axis.
    Its style's `minWidth` or `width` sets the floor, so a product declares its layout's width there.
  - Each axis that scrolls has a bar in a gutter of its own (`kGutter`, 10 dips, the 6-dip thumb 2 dips
    in). The vertical gutter runs the full height, so the corner where the two meet is its and does
    nothing. The view's child clip is its viewport, so the hit test finds a bar before the content.
  - A tilt, or Shift with the upright wheel, scrolls across; Shift turns Page Up and Down, Home and
    End across; the arrows scroll both ways when the view itself is focused. A notch asking only for
    an axis the view does not scroll passes on to what is outside it.
  - The focus is revealed on both axes; a control wider than the view is shown from its start.

  Either way the view clips its content and sizes itself from its style, never from the content, and
  scrolling moves the content's bounds and lays nothing out again. A view that should keep the wheel
  while it scrolls opts in to the scene's wheel latch (§9) with `setLatchesWheel(true)`; the
  default does not.
- `Tabs` (M36) is a strip of titles over one page shown at a time: a press on a title or Space
  and Enter on a focused one select it, Left and Right, Home and End move the selection and the
  focus along the strip; a hidden page takes no space and its children are no tab stops. Each
  title is a tab in semantics, the selected one checked.
- The gallery in `keel/ui/widgets/tests/references/gallery_{1x,2x}.png` is the widget set's
  reference screenshot (buttons, a toggle, a slider, knobs, a meter, a dropdown, tabs, text fields,
  a text area, a path field and a list).

## 12. Binding and hot reload (`ui/bind`, `ui/hotreload`)

- `ParameterBinder` connects range controls and toggles to a `processor::ControlBridge`: a
  control takes the parameter's name, current value, default, step count and the table's own
  text formatting; its edits become bridge edits inside gestures, so hosts see begin/change/end.
  Host and preset changes come back through the bridge's snapshot polling and the store's
  listener; a control being dragged ignores the echo of its own edits (R-UI-06: the UI never
  touches the audio side). `bind(Dropdown&, ...)` (M35) binds a dropdown to a stepped parameter:
  the options are the table's text for every step, a choice is an edit inside a gesture, and host
  values come back through polling; the poly synth's waveform is one.
- **Who publishes what polling reads.** `processor::Instance` publishes the pipeline's snapshot after
  every block it processes, whatever its model answers, and after every flush it runs once
  configured (ADR-0007, amended 2026-10-03). So automation that reaches a plug-in only through its
  audio thread - a host that never calls the controller, a zero-sample VST3 call, a CLAP
  `params.flush` - moves an open editor's controls at its next poll, as `EditSource::Host`, with
  nothing sent back to the host, nothing marked dirty and nothing to undo. A product and its editor
  publish nothing: until that date nothing did, and Chaos Engine's Dropdown showed family 0 while
  the host had set family 2. Publication carries data only; the listeners run on Control, inside
  `Editor::poll()`. `keel/ui/bind/tests/host_automation_test.cpp` binds a real Dropdown and a knob to
  `testing::Host` and never publishes by hand, and an editor opened after the automation binds to
  the values the store holds.
- `MeterBinder` reads the `Feeds` meter mailbox on each poll and forwards the peaks. It is the only
  binder over a feed; the others — `voices`, `product`, `deadlines` — a product reads for itself in
  `Editor::onPoll()`, the hook `Editor::poll()` calls after the binders have run. `poll()` itself is
  not virtual, so an override cannot leave the parameter and meter binders unpolled by forgetting to
  call the base: that failure would show up as a host's automation no longer moving the controls,
  which looks nothing like its cause. EARTHQUAKE's E15 drew no voice count at all because this hook
  did not exist (2026-09-19).

  **The hook is reached FROM `poll()`, so what it calls must not poll.** A product moving off the
  animating-element workaround usually has a `refresh()` that calls `poll()` itself, which was
  correct while the element was the only caller and is `poll() -> onPoll() -> refresh() -> poll()`
  the moment the hook takes over: High Wired Nerves' test binary died of a stack overflow at the
  first test that polled, from a clean build with no warning (2026-09-21). `poll()` now refuses
  re-entry - an assertion in Guarded, an early return everywhere - so the symptom is a readout
  that does not update rather than a host process that vanishes.

  **`onPoll()` is where a periodic update belongs, and `setAnimating` is not.** Two products invented
  the same workaround independently — a zero-sized element left permanently animating, to get a
  callback every frame — and one shipped it to the owner. A window re-invalidates itself at the end
  of every paint while anything in the scene animates, so a permanent animator repaints the whole
  editor every frame for as long as it is open, changed or not. Animation that ENDS is what
  `setAnimating` is for; the test that tells the two apart is that **the scene must settle**: drive
  frames until `Scene::animating()` is false and fail on a budget. A Moment In Time's editor settles
  after 163 frames because a meter is decaying to its floor, which is correct; the framework's own
  poly synth editor settles after 1, and its test then injects a permanent animator and requires the
  budget to be reached, so the check is known to be able to fail (2026-09-21).
- `PresetBar` (M16, docs/PRESETS.md) is previous / name / next / Browse / Save, then KEEP, EXPORT BANK and IMPORT
  BANK (the owner's order and High Wired Nerves' row, 2026-10-02), over a `presets::Library` the bar
  owns for the editor's instance; the label carries a trailing asterisk while the state is modified, and the bar
  refreshes on its own actions, on library changes and on every parameter change it hears from the value store.
  It asks its parent for the room of one fold whatever fold it is in (`setPreferredFold`; by default the preset
  buttons and a "..." menu of the last three), takes a row's spare room before anything beside it up to the room
  of every button, gives up room before anything beside it, and short of every button's room folds the last
  three into the menu, then drops that too (PRESETS.md §4). Keel's template gives it a row of its own and asks
  for every button.
- `PresetBrowser` (M18) is what Browse opens: a scrim under the scene root (it paints over the editor and swallows
  presses beside its panel) with the list of factory and user presets, a name field, a tags field (the first tag
  is the category; Save as gives a new preset the field's tags, Retag rewrites a user preset's, M34) and load,
  save as, rename, retag and delete. The bar creates it once, shows and hides it (an element is never destroyed from inside its own event),
  re-anchors it below itself on every layout, and the two forget each other when either leaves the scene. Every
  control in it carries a tooltip saying what it does (docs/PRESETS.md §4).
- `MatrixPanel` (M30, docs/MODULATION.md §6) binds to `mod::MatrixSurface`, the matrix's control-side editing
  facet: the sources, destinations and connections as lists, Connect, the selected connection's depth, polarity,
  curve and enabled controls, Remove; edits land in the matrix at once and are committed through the product's
  hook when complete (a depth drag at its gesture's end).
- `MsegGraph` and `MsegEditor` (M31, docs/MODULATION.md §6) bind to one MSEG source of a surface: the plot
  draws the runtime's own segment curves and edits points, bends and markers with the pointer and the keys,
  committing a drag at its gesture's end; the editor adds the marker toggles, the release mode, Remove and
  a readout. `MatrixPanel` opens the editor in a `Sheet` under the scene root for the selected MSEG source.
- `Editor` owns the scene and both binders for one instance; a product derives from it and
  builds its tree in `build()`. Adapters and the standalone shell poll it at about 30 Hz from a
  window timer, which is also the rate at which meters refresh.
- **Size policy (M64, docs/adr/0047-resizable-editors.md).** An editor says how it may be resized with
  `setSizePolicy` in `build()`: `Resizing::Fixed` (the default, and what every editor had before),
  `Reflow` (any size between a minimum - by default the preferred size - and an optional maximum,
  optionally in proportion; the layout uses the room) or `Zoom` (the preferred layout magnified within
  a range). `EditorSizing` is the arithmetic every host of an editor shares: it fits a proposal in
  device pixels to the closest allowed size, gives the same answer when asked again, never grows a
  proposal that is not below the minimum, holds proportions with the width as master, and turns a size
  into an `EditorGeometry` (layout and zoom) and back exactly. `requestLayoutSize` and `requestZoom`
  ask the host for a size from the product's own interface. The geometry a person chose is the
  instance's `EditorState`: saved with a project and never with a preset, so a project reopens its
  editors at their size. Under Reflow that size is the stored layout times the stored zoom, so a
  project saved while a product used Zoom reopens at the size the person saw after the product moves
  to Reflow (2026-09-25; Spectral Scrambler had reopened at its unzoomed 960 x 948 on an 800-dip
  screen). With nothing recorded, a resizable editor opens within its monitor (`EditorSizing::opening`,
  ADR-0047's amendment of 2026-10-21). It opens at its preferred size when that fits, and otherwise at the
  largest allowed size within the monitor's work area less 16 x 80 dips for the host's frame. It is never
  below its smallest size, and it records nothing (Inside your Head's 1280 x 800 editor had filled a
  1280 x 800-dip screen, and a host's title bar cut off its bottom strip).
- `FileWatcher` and `ThemeReloader` poll modification times from the UI thread (no watcher
  thread, nothing that runs inside a host unasked) and re-merge the theme file over a base
  theme; a malformed file keeps the previous theme and reports the error.

## 13. Hosting and the M6 gate

- **CLAP.** `clap.gui` (Win32, embedded; resizable since M64) is implemented in the adapter when
  the UI is built: `create` makes the editor, fonts and a renderer at the size the instance recorded;
  `set_parent` creates the embedded window under the host's HWND with the parent's DPI context; sizes
  are physical pixels; `set_scale` answers sizes asked before there is a parent, after which the
  window's monitor wins; `can_resize`, `get_resize_hints`, `adjust_size` and `set_size` follow the
  editor's size policy, and the product's own requests and monitor changes go to the host's
  `request_resize`; a 30 Hz timer polls the instance. An editor with nothing recorded fits its monitor
  in `get_size` and again in `set_parent`. A `set_size` that confirms the editor's size records nothing.
- **VST3.** `IPlugView` (M8; resizable since M64): `canResize`, `checkSizeConstraint` and `onSize`
  follow the size policy; the host's content scale answers `getSize` before `attached` and the
  window's monitor after it, and a size that differs is asked of the host's frame with `resizeView`. An
  editor with nothing recorded fits its monitor in `getSize` and again in `attached`, and an `onSize` that
  confirms its size records nothing. A bundle opts in with
  `keel_add_clap_plugin(... EDITOR <type> EDITOR_HEADER <header>)`, which expands
  `KEEL_CLAP_PLUGIN_WITH_EDITOR`; the reference chain ships with its editor.
- **Standalone.** `keel-ui-demo` opens the reference chain's editor in a window (the chain runs
  offline on the tick so the meter moves) or writes it to a PNG (`--screenshot out.png [scale]`).
  An app built with `keel_add_standalone_app()` opens its editor in a window resizable within the
  editor's size policy and keeps the size in the session (M64).
- **Gate (ADR-0011).** Evidence: reference screenshots of shapes, text at 1×, 1.5× and 2×, the
  widget gallery and the editor at 1× and 2×; the editor frame benchmarks below. Verdict: the
  in-house renderer continues. Shapes and text are pixel-exact where the design promises it,
  legible at fractional scales, identical across backends by construction, and the frame costs
  leave room; no Skia backend is needed. The `Painter` boundary stays in place.

| Frame (MSVC, integrated Intel GPU, quiet machine, 2026-09-04) | Median (Release / Guarded) | Allocations per frame (Guarded) |
|---|---|---|
| editor grid at 4K: 48 panels, 144 knobs, 1 416 commands, static | 1.5 / 1.7 ms | 1.4 |
| same, every knob and meter animated | 3.2 / 3.1 ms | 290 (the frame builder's miss set for 144 new arc masks) |
| 12 panels at 1080p, animated | 1.2 / 0.9 ms | 73 |
| scene side only (layout and recording) at 4K, animated | 0.36 / 0.47 ms | 0.05 |

Benchmark names: `ui_widgets_editor_{4k_static,4k_animated,1080p_animated}_frame`, `ui_widgets_editor_4k_scene_only`.
Before the fixed-width value labels and reusable arc paths, an animated frame relaid out the
whole tree and allocated about 8 400 times; the scene side cost 0.9 ms. Text labels now reshape
on `setText` and request a layout only when their advance changed.
