# Visual language foundations

Status: foundational implementation on codex/visual-language-20260929. This document distinguishes delivered APIs from later renderer research. Verification results accompany the development build in dist/visual-language-20260929 in the main checkout.

## Audit of the current implementation

- Colors, metrics and four typography roles live in ui/core Theme, addressed by hashed semantic names. Dark and light factories exist; JSON merges are transactional. Default colors are centralized, rather than literal colors spread through every widget.
- Widgets paint through Painter into retained display lists. The backend supports solid, linear and radial fills (up to eight stops), paths, strokes, rectangle clipping, opacity layers and scene-owned images. GPU presentation is not evidence that every shape is evaluated on the GPU.
- Knob, toggle and meter depth already uses a shared metric and lighting colors. Knob radii/proportions, pointer geometry, toggle shape, some padding, gradients and material treatment are still chosen by widget code. Changing an accent does not change these decisions.
- Panels paint one rounded fill and border. Products drawing their own backgrounds or controls repeat these material decisions. Shared helpers can remove this need without changing products in this slice.
- ThemeFont stores family, size and weight, but Label resolves the default font regardless of family. A scene-owned family registry is needed; font files must be supplied by the product or loaded from the local system, never redistributed without rights.
- Scene::setTheme invalidates shape/layout and repaint. Runtime switching already exists at scene level. There is no subtree theme scope, so mixing component families requires custom painting today.
- Rendering and animation belong to the UI thread. Scene damage, display-list reuse, glyph caching, image storage and the native window's pacing already exist. New effects should reuse these mechanisms rather than add an audio-thread path or perpetual timer.

## Decision

Retain Theme as the resolved token bag and keep the default widget path unchanged. Add a typed visual-design value that composes a palette with independently selectable material, geometry, typography, lighting and motif settings. Compile that value into existing and extended tokens. Small named recipes are examples of composition, not fifteen renderer implementations.

Element owns optional complete theme snapshots for subtree/component overrides. Descendants use their closest override; a scene theme remains the fallback. This avoids borrowed lifetimes and mutable shared caches. Switching an override invalidates descendants. A component-family override is a copy of a resolved theme with only selected tokens changed.

Reusable surface/dial painting consumes the resolved tokens. The first integration covers panels, knobs, buttons, switches and sliders. Existing parameter mapping, gestures, hit testing and semantic roles are not replaced. Irregular ink changes paint geometry only. Standard text, focus and value indications remain legible.

A development-only native Theme Explorer composes and edits designs, exports/reloads versioned JSON, creates deterministic constrained combinations and renders the same controls in eight aesthetic systems. It has no plug-in identity and delivers no VST3 to Live.

## Effects placement and limits

| Vocabulary | Initial implementation / correct home |
|---|---|
| Linear/radial/multi-stop gradients, clipping, translucency | Existing Painter primitives. |
| Emission, edge light, soft shadow, inset/metal/glass appearance | Bounded analytic gradients and a small fixed number of vector layers. Glass is a translucent/reflection treatment, not backdrop blur. |
| Grain, hatch, grid, scanline, orbital marks, imperfect ink | Deterministic bounded procedural vector motifs. Pattern density is capped; no random regeneration each frame. |
| Artwork, collage, stickers, torn paper, complex spray and scratches | Product-owned images through Scene image storage; cache at preparation/size/theme changes. No assets or fonts are downloaded here. |
| True bloom, backdrop blur, optical distortion, pixelation, halftone | Future offscreen/shader work with area/texture/pass budgets, device-loss handling, software fallback and measurement. No claim these filters already exist. |
| Animated gradients, pulses, organic motion | Future optional animation policies. No perpetual animation in the initial recipes; existing toggles retain their finite transition and can use reduced motion. |
| Masks beyond rectangular clipping | Future renderer extension; rectangle clipping must not be advertised as arbitrary masks. |

Eight initial showcases: Classic Dark, Bright Studio, Neon, Phosphor, Glass, Laboratory, Art Brut and Orbital. The same vocabulary also supplies starting points for UV (emission + violet palette), holographic (spectral accents + glass), retro digital (grid/scanlines + square geometry), industrial (metal + hatch), street art (ink + supplied artwork), psychedelic (orbits + spectral palette), bio-organic (rounded membranes + supplied artwork), minimal luxury (matte + restrained palette/spacing) and surreal (floating composition). These are starting points, not claims of full authored artwork or new controls for every style.

A first slice does not add sequencers, keyboards, patch cables or scope/spectrum DSP. Future widgets can consume the same tokens and paint helpers; the existing interaction models remain the source of truth.

## Verification plan

Verify default-gallery compatibility, scoped theme ownership/invalidation, design JSON round trips and invalid input, palette/style independence, contrasts, unchanged control gestures/semantics, finite geometry and bounded recording cost. Render and inspect the native eight-style atlas and individual pages. Measure recording and full software render separately at declared scales; report actual observations, not predicted speedups. Complete applicable Windows compiler/configuration and sanitizer gates before claiming integration readiness.

No new runtime dependency, GPU shader, audio-thread operation or product-state field is required. Designs are UI preferences; products decide whether and where to persist them, independently of audio presets.

## Define a product identity

```cpp
#include <keel/ui/core/visual_design.hpp>
#include <keel/ui/core/scene.hpp>

namespace visual = keel::ui::visual;
auto design = visual::recipe(visual::StylePreset::Laboratory);
design.palette = visual::palette(visual::PalettePreset::Violet);
design.style.geometry.dial = visual::Dial::Ring;
design.style.lighting.glow = 0.65f;
design.style.surface.material = visual::Material::Emission;
design.style.motion.reduced = true;
if (visual::validate(design).ok())
    scene.setTheme(visual::compose(design));
```

Use the same resolved value with `element.setThemeOverride(theme)` for a component or subtree. Clear it with `clearThemeOverride()`. A scope owns a complete snapshot, not a live delta; changing the global palette does not silently alter a local snapshot. For a knob family, apply a shared design value to each family container/control. Recompose those snapshots when the product wants a family-wide update. No registry of widget type strings is required.

Dropdown-owned root popups inherit the initiating dropdown's scope, including changes while open. A product-created popup must be assigned the initiating control's theme explicitly. Scene-owned tooltip painting still uses the scene theme; per-anchor tooltip styling is a later integration.

Register a loaded font with `scene.setFontFamily("numeric", fontId)` and set `design.style.typography.value.family = "numeric"`. The ID must belong to the scene's FontLibrary, which must outlive the scene. Unregistered names fall back to the default face. Changing the library clears its family registry and invalidates text; registering/rebinding a family also invalidates text. Label, TextField, TextArea, ListView and Dropdown resolve roles through this path; controls that own labels inherit it. No font file is included in design JSON. The explorer optionally loads Consolas from the Windows installation, without copying or bundling it.

`visual::toJson(design)` writes version 1. `visual::fromJson(text)` returns a separate candidate: apply only after success. Unknown versions, missing fields, invalid enums, out-of-range/nonfinite values and documents larger than 64 KiB are refused. Unknown extra fields are ignored. Invalid in-memory designs return default dark from `compose`; call `validate` to report the actual error. Products choose their appearance preference location independently of parameter/preset state.

### Token coverage

The 23 color roles cover base/elevated surfaces, three accents, text, border/track/focus, warning/error/success, selection/disabled/modulation/automation, meter low/mid/high and lighting. Existing widget color keys retain their names. Secondary accents are consumed by the material painters. Additional status, automation, modulation and meter-mid roles are vocabulary for product/new-widget use; this slice does not invent those behaviors.

Material, motif, dial shape, border, radius, glow, highlights, surface opacity and depth reach the paint helpers. Existing explicitly assigned Panel radius/border choices remain authoritative. Geometry spacing/padding are exported layout recommendations: layouts still own their bounds and must consume those values explicitly. Theme switching never overwrites a product's layout. Separate panel/control radii, font tracking/case/effects, arbitrary control proportions and general hover/easing policies are future API work. Only the finite toggle duration and reduced-motion policy are implemented.

The helpers are original C++ vector rendering. They use reusable paths and existing backend coverage/image caches; they do not promise allocation-free recording, GPU-only geometry, or constant raster cost. Marks per surface are bounded, but pixels covered and retained display-list storage still cost time and memory. Halos stay within element allocations so existing damage tracking covers them. There is no new timer, audio processor, parameter, plug-in ID or perpetual animation.

### Contrast checks

`assess` reports nominal text and secondary-text contrast against panel/raised colors, and focus against panel/background. `generate(seed)` chooses bounded combinations and corrects text/focus colors against opaque base surfaces. Its targets are 4.5:1 text and 3:1 focus, informed by [W3C text contrast guidance](https://www.w3.org/WAI/WCAG22/Understanding/contrast-minimum.html) and [non-text contrast guidance](https://www.w3.org/WAI/WCAG22/Understanding/non-text-contrast.html).

These are nominal palette checks, not an accessibility certification. Composited translucency, textured artwork, disabled indicators, small hit targets, color-vision differences and actual focus/active states need rendered inspection. A low-contrast manually authored palette is reported rather than silently recolored. Keyboard, semantic and parameter interactions stay in the existing controls.

## Theme Explorer

Build target `keel_theme_explorer` when `KEEL_BUILD_TOOLS` and `KEEL_BUILD_UI` are enabled. The executable is under the build tree's `tools/theme_explorer/<config>/`.

- No arguments: native editor with independent palette/style selectors; corner, emission, texture and reflection sliders; finite-motion switch; deterministic concept generation; JSON export/reload.
- `--design <file>`: open/save that preference file. Otherwise it uses `visual-design.json` in the working directory.
- `--render-all <directory>`: eight PNGs and corresponding JSON files, plus an atlas of the same controls.
- `--verify <directory>`: render the editor and exercise actual semantic edit/button callbacks through generate, export, reload and malformed-load preservation. Registered as `keel_theme_explorer_verify` in CTest.

The graph trace and meter levels are illustrative static data. There is no DSP engine or live metering connection in this development tool.

## Next increments

1. Expand per-widget coverage: styled text fields, menus/tabs/tooltips, modulation/automation rings, scope/spectrum/waveform frames, sockets and cables. Reuse existing interaction/parameter contracts.
2. Add independently authored artwork layers: fixed seed/size/scale cache keys, image memory budgets and source/license records. This enables richer collage, torn paper, marker and spray treatments without one fixed street-art theme.
3. Prototype bounded offscreen effects: one isolated blur/bloom pass, reduced-resolution buffers, affected-area caps, cache invalidation, device-loss recovery and measured software fallback before exposing public tokens. True glass refraction/distortion needs a backdrop contract first.
4. Add explicit layout/typography policies and rendered accessibility/state matrices. Assess theme changes during capture, disabled/hover/focus, multiple DPI values and dense editors before extending motion.
5. Benchmark cold/warm, animated and large-editor workloads on actual presentation backends. Retained static scenes need no continuous repaint; a small offscreen benchmark is not a DAW responsiveness claim.
