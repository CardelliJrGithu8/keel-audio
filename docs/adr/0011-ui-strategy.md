# ADR-0011: In-house retained UI and GPU renderer behind a Painter boundary

Status: Accepted, gated at M6 (2026-09-03)

## Context

R-UI-01…06: GPU acceleration, vector graphics, HiDPI, identical rendering across platforms, animation, custom audio widgets, accessibility, theming, host embedding, hot reload, and complete separation from DSP. Rendering consistency between Windows and macOS matters for a product company; retrofitting GPU rendering is expensive (W-07).

## Options

- **A. In-house retained element tree, display-list `Painter`, in-house GPU renderer (D3D11, Metal, OpenGL/Vulkan), text via FreeType + HarfBuzz behind interfaces, accessibility bridges from a semantic tree, hot-reloadable layout/theme files.** Full ownership, consistent output; largest effort; text and anti-aliasing quality are the risks.
- **B. Same tree with Skia as the rasteriser.** Proven quality and GPU paths; large build and binary, heavyweight dependency shaping the paint API if not isolated.
- **C. Thin abstraction over platform 2D APIs (Direct2D, CoreGraphics, Cairo).** Small; inconsistent anti-aliasing and text across platforms; Linux weak.
- **D. Web view UI.** Fast design iteration; inconsistent inside hosts, heavy, poor fit for meter-heavy UIs and low-latency feedback.
- **E. Immediate-mode GPU toolkit.** Fast to build; accessibility, text quality and theming below professional standards.

## Decision

Option A with a hard boundary that keeps Option B available: widgets and layout draw only through `ui/paint::Painter`, which records a display list; any rasteriser that consumes display lists can be swapped in. The in-house renderer uses stencil-or-coverage anti-aliased path filling, signed-distance primitives for rounded rectangles and circles, texture atlases for glyphs and images, layers for opacity and effects. Software fallback is the platform's software GPU path (WARP, Metal on any Mac, Mesa), not an in-house rasteriser. Text: FreeType and HarfBuzz behind `GlyphRasterizer` and `TextShaper` interfaces; platform text engines can replace them later. Accessibility: semantic tree mirrored to UIA, NSAccessibility and AT-SPI. Hot reload applies to layout and theme files, not C++ code.

**Gate:** at the end of M6, measured rendering quality (reference screenshots, text legibility at fractional scales) and effort decide whether the in-house renderer continues or a Skia backend is added behind `Painter`. Widgets are unaffected either way.

## Consequences

- The UI is the largest single investment (XL) and runs in parallel with M7–M9.
- Fonts shipped with products must be OFL or licensed; the default is an OFL font.
- Linux embedding targets X11; Wayland-native plugin embedding is a non-goal for v1.

## Revisit when

The M6 gate fails, or platform text quality requirements (complex scripts, hinting) exceed what FreeType/HarfBuzz deliver in our renderer.

## Implementation notes (M6a, 2026-09-04)

- The "stencil-or-coverage" choice is settled for this version as CPU exact-area coverage composited by the GPU, with signed-distance rounded rectangles and analytic rectangle edges in the shader (docs/UI_DESIGN.md §3 records the options and measurements). Output is identical on every backend; the Metal backend will be a small file.
- `ui/paint` and `ui/gpu` (Direct3D 11) are in place with WARP pixel tests and reference screenshots at 1× and 1.5×. A static 4K frame of 1 729 instances costs 7.0 ms on the integrated GPU, 1.9 ms at 1080p; the CPU side of a cached frame is 0.26 ms. The gate's quality question is answered so far for shapes (exact edges, symmetric corners); text legibility is M6b's evidence.
- Text (M6b), the element tree and windowing (M6c), widgets, binding and the CLAP GUI extension (M6d) follow; the gate is evaluated after M6d.
- M6b, M6c and M6d (2026-09-04): text on FreeType and HarfBuzz behind `ui/text`, the element tree with flex layout and input routing in `ui/core`, Win32 windows in `ui/platform`, the widget set, parameter and meter bindings, theme hot reload, the CLAP GUI extension, the reference-chain editor and `keel-ui-demo`.
- **Gate decision (2026-09-04): the in-house renderer continues; no Skia backend is added.** Evidence in docs/UI_DESIGN.md §13: reference screenshots of shapes, text at three scales, the widget gallery and the editor; frame benchmarks of a 144-knob editor at 4K on an integrated GPU. The `Painter`/`DisplayList` boundary remains so that the decision can be revisited without touching widgets.
- Remaining UI work is listed in STATE.md (partial presents, path clips, text fields and lists, the UIA bridge on the semantic tree, layout files for hot reload); Cocoa and Metal arrive with M11.
