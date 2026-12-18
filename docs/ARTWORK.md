# Material artwork for native KEEL editors

## Material Kit 04 and native action plates

Kit 04 (`assets/visual-kit/v4`) adds Jade ceramic and Ruby lacquer caps, Nocturne metal and
Chalk mineral panel sheets. Originals and exact built-in image_gen prompts are retained with
SHA-256 bindings and measured alpha/crop records. `materialKit04::assets` supplies setup recipes.
Earlier catalog namespaces and Kit 02's default gallery remain unchanged.

`artwork::ButtonLook(Image, ButtonStyle)` is an optional face for the existing native `Button`.
Register it with `Scene::addLook`, then call `Button::setLook`. It paints a native rounded face,
an inset rectangular texture, native hover/pressed overlays and a border. The ordinary Button
owns its native Label, focus overlay, sizing, pointer/keyboard behavior and semantic Invoke.
`ButtonStyle::opacity` is bounded to 0..0.25 and multiplied by `metric.artwork.strength`;
`padding` is bounded and at least the corner radius so opaque texture corners stay inside the face.
Nonfinite style metrics use bounded defaults. No image decoding or registration occurs in the look;
display-list recording storage warms on the UI thread like other looks.
Threads: Control/UI only; painting is not an audio-thread API.

Artwork-off/high-contrast suppresses bitmap draws. Missing/released/foreign IDs, invalid crops and
atlas refusal retain the native underlay. A known-refused image is recorded in a zero-opacity
layer for recovery observation; it is not composited over the native face. This path has real
layer/render-target work and may allocate in the renderer; no GPU allocation/performance claim
is made. After recovery, a second paint may be needed to uncover the image. Small faces with no valid
inset well remain vector. Low texture opacity is not a contrast guarantee for arbitrary art or
custom theme colors; inspect captions and state cues with the product's actual palette.

`keel-material-studio --kit 04` renders new native parameter groups, a fader strip, material action
plates and a stereo meter well, with opaque caption surfaces. Meter levels are fixed specimens,
not acquired audio. Each has 100/150/200% and high-contrast variants. The accompanying offline
shelf covers all 18 materials and links to native previews. `design-recipes.json` remains authoring
planning data; no JSON runtime layout importer is added. See the Kit 04 README and
`docs/verification/material-kit-20261106.md` for exact execution scope and adoption limits.

Material Kit 01 supplies three generated 3D knob caps (graphite, ivory ceramic and teal enamel)
and a brushed graphite panel texture. Originals, measured crops, generation prompts and rendered
native previews live in `assets/visual-kit/v1/`. These are opt-in materials; existing editors do
not change until a product registers and selects a look. No plugin binary is delivered by this kit.

## Use a material knob

Include `<keel/ui/widgets/artwork.hpp>` and `<keel/image/image.hpp>`. During editor setup on the
control thread, decode the original and prepare a small runtime copy. A 256-square copy supports
the kit's 48–128 DIP controls through 200% display scaling. All four originals are 1254-square:
registering all originals would exceed the default 2048-square atlas even if the source is cropped.

```cpp
base::NonRealtime nrt;
auto decoded = image::load(nrt, assetPath); // or image::decode(nrt, embeddedBytes)
if (!decoded.ok()) { /* report the setup error; keep the normal vector look */ }
else {
    auto small = image::downsampleRgba(nrt, decoded.value(), 256, 256);
    if (small.ok()) {
        auto id = scene.images().create(std::move(small.value()));
        if (id.ok()) {
            // Graphite's measured square source crop, normalized to the original 1254 pixels.
            ui::artwork::Image cap{id.value(), {144.f/1254, 138.f/1254, 968.f/1254, 968.f/1254}};
            scene.addLook("product.graphite", std::make_shared<ui::artwork::KnobLook>(cap));
            knob.setLook("product.graphite");
        }
    }
}
```

All three caps share fixed upper-left illumination. KEEL keeps the cap stationary and draws the
pointer and origin/value arc from the real normalized value over the standard 270-degree travel.
Labels, focus ring, hit target, drag, wheel, keyboard, gestures, parameter binding and semantics
remain the standard `Knob`'s. `KnobStyle` offers a line or dot pointer and a bounded body ratio.
Colors use the existing `look::ink` roles; no pointer, scale or text is baked into the images.

An `artwork::Image` contains an id and normalized crop, with no scene/pixel/renderer reference.
One registered look can serve many controls in its scene; share its image id. Image-store updates
keep the crop stable across resolutions. Replacing a released image requires a new id and a new
look registration. Looks referring to another scene's ids draw vector fallback.

`Painter::imageStore()` is a borrowed const pointer for this paint only. A display list retains its
own shared store; never retain the borrowed pointer in a look or read it from an audio thread.

## Framed material panels and image fit

Register `artwork::PanelLook(artwork::Image{textureId}, artwork::PanelStyle{0.18f, 8.f})`, then select
it with `panel.setLook(name)`. The normal rounded frame surrounds an inset rectangular material
well. Padding is at least the corner radius, so the picture never covers rounded corners. This
is a framed rectangular well, not a rounded-image clipping API. Center cropping preserves aspect;
`artwork::coverCrop(sourcePixels, destinationSize)` is reusable for editor thumbnails too.

`metric.artwork.strength` (0..1) scales panel opacity. Keep decorative texture subtle; place text
on a suitable solid surface and assess the rendered contrast for the product's palette. The kit
does not establish contrast for arbitrary user photographs or custom themes.

`metric.artwork.enabled = 0` disables bitmap draws on both looks. `visual::highContrast()` sets it
automatically, and theme JSON exports preserve both artwork metrics. Follow system preferences
through the product's existing Appearance workflow. The artwork look itself never queries the OS.

## Resource and fallback behavior

Decode/downsample/register before painting. `image::downsampleRgba()` is a bounded, allocating
control-thread area filter for smaller RGBA images. It filters alpha-weighted sRGB bytes, returns
straight alpha and removes hidden-color edge bleed; it performs no linear-light color conversion
and no enlargement. The four 256-square runtime copies retain exactly 1 MiB of CPU pixels together,
plus their renderer atlas storage. Original source PNGs are kept unchanged.

Missing, released and invalid-crop art gives a native vector knob or plain panel. A vector underlay
also covers the first frame in which a renderer refuses an otherwise optimistic image id. A refused
id remains recorded underneath fallback, so atlas recovery can still invalidate its element. Store
status reflects the last renderer, so a newly recovered renderer can need a second paint to reveal
the image previously covered by fallback. Knob look reach is zero; shadow-free material and pointer
geometry stay within the face. Standard widget focus overlays keep their existing behavior.

## Preview and validation

Build target `keel_artwork_showcase`, then run:

```text
keel-artwork-showcase --out <new-preview-directory> [--assets <kit-directory>]
```

It renders actual KEEL widgets at 100/150/200%, with 48/56/88/128-DIP knobs, endpoints, bipolar
origin, keyboard focus, disabled controls and a high-contrast panel. It checks the default atlas
reports zero image refusals. `keel_artwork_showcase_renders` runs it through CTest.

`ui_artwork_*` regressions cover first-frame refusal, released space recovery, renderer recreation,
resolution updates, missing/foreign ids, invalid crops/geometry, rendered tiny-control containment,
light/dark pointer ink, bipolar travel, disabled opacity, theme export, panel geometry and unchanged
mouse/keyboard gestures/semantics. The warmed scene recording allocation check uses Guarded's
allocation interposition; this is not an audio-thread permission to call the painting API.

See the delivery verification receipt for actual toolchains/results. Native-window GPU, DAW,
listening and macOS behavior are not inferred from offscreen software renderings.

## Material Kit 02 and additional control looks

Material Kit 02 (`assets/visual-kit/v2`) adds copper/charcoal, frosted amethyst and satin cobalt
caps, two panel materials, and a graphite/chrome fader thumb. Its manifest and generated
`catalog.hpp` provide stable setup recipes so a product need not transcribe crop coordinates.
The generator verifies source bytes against SHA-256 before emitting recipes. PNGs are CMake
configuration dependencies of the material studio, so changed original bytes invalidate that
generation step. The catalog holds filenames and normalized crops; it never holds scene IDs.
Assets can be embedded with the existing resource compiler or deployed with the product's assets.

Load and prepare images on the control thread as in the example above. Then register either new
look in the existing scene library:

```cpp
scene.addLook("product.fader", std::make_shared<ui::artwork::SliderLook>(
    cap, ui::artwork::SliderStyle{12.f, 28.f}));
slider.setLook("product.fader");
scene.addLook("product.switch", std::make_shared<ui::artwork::ToggleLook>(cap));
toggle.setLook("product.switch");
```

`SliderLook` paints a native rail, origin notch and bipolar value fill under a stationary material
thumb. `SliderStyle` controls its dimensions within the face. Its center travel matches the
standard Slider's fixed 7-DIP endpoint inset and minimum 1-DIP track; the along-axis extent stays
within both endpoint margins. Faces shorter than 14 DIP get a simple vector fallback. This is a
skin for existing input geometry, not an enlarged-thumb drag API.

`ToggleLook` paints the normal 36-by-20-DIP track and its native thumb travel. Checked state changes
the track immediately; the existing Toggle tween controls the thumb's position. Its material well
is inset inside the native rounded/circular frame, and a native two-tone index stays over it.
`ToggleStyle` bounds the material thumb ratio. These looks support both normal and disabled states,
retain hover/press cues and fallback observation, and follow the same high-contrast disable token
as the knob and panel looks. The owning widgets retain focus, labels, gestures and semantics.

`keel_material_studio` renders a native collection at 100/150/200%, plus a full high-contrast
collection. Its `--system <id>` option composes the materials with an existing visual system's
theme, for example `luxury` or `studio`; it adds no new built-in theme identity. High-contrast
rendering checks that the display list contains zero bitmap draws. The six runtime images retain
1.5 MiB CPU pixels; rendering checks zero atlas refusals. The software preview is not native-window,
GPU, DAW or Mac qualification. See `docs/verification/material-kit-20261014.md` for actual gates.

## Material Kit 03 and offline design authoring

Kit 03 (`assets/visual-kit/v3`) adds titanium/champagne, walnut/ebony and smoked amber glass caps,
plus an Aurora panel texture. It reuses the existing artwork looks; native input, state cues,
focus and high-contrast fallback remain unchanged. `materialKit03::assets` contains four strict,
hash-checked setup recipes. Kit 02's namespace and generated output remain unchanged.

The local `browser.html` indexes all 14 materials across Kits 01–03 with search, role filters,
dark/light specimen surfaces, measured crops and canonical setup snippets. Rebuild it with
`scripts/build_design_browser.py`; it reads retained PNGs and never edits image pixels. Browser
specimens are CSS/source-image studies, distinct from executed native widget previews.

`scripts/design_asset_budget.py` checks full-image RGBA storage and estimates crop sampling for
requested knob diameters/scales. It validates the three composition plans in
`assets/visual-kit/v3/design-recipes.json`; these are planning data, not a runtime layout API.
Atlas area checks alone never establish packing or residency. Read the generated `budget.json`
for explicit preparation assumptions and warnings. The native gallery selects Kit 03 through
`keel-material-studio --kit 03`, retaining Kit 02 as its default.

Guide: `assets/visual-kit/v3/README.md`. Actual scoped evidence and limits:
`docs/verification/material-kit-20261016.md`. These additions are opt-in source offers, with no
automatic product upgrade or installed-plugin appearance change.

## Consumer requirement retained

High Wired Nerves has reported dense-row button captions overflowing after flex shrink. A separate
content-safe button pass should assess measured text plus padding minima, deliberate truncation or
reflow, primary/secondary/destructive variants and states at small widths/DPI/font scales. Framework
control sizing and product row crowding need separate evidence. This material kit does not fix that
consumer's layout and does not modify or deliver its plugin.
