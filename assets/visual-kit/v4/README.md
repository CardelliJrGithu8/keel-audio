# Material Kit 04 — Jade, Ruby, Nocturne and Chalk

Four new built-in image_gen originals add a jewel-like green ceramic cap, a ruby lacquer cap,
a quiet blue-black metal sheet and a warm mineral-white sheet. The original PNG bytes are retained
unchanged. Exact generation prompts are in `prompts.json`; `manifest.json` binds each source hash,
measured crop and setup recipe. `inspection.json` records measured alpha, rather than assuming an
RGBA file is transparent. All originals are 1254 square, irrespective of the requested prompt size.

## Use the shelf

Open [browser.html](browser.html) for the searchable 18-material shelf, source specimens, hashes,
setup snippets and links to native renderings. CSS specimens are authoring aids. The native
previews are actual KEEL Scene/widgets/software-renderer output; neither is a DAW screenshot.

The native Kit 04 gallery includes paired material parameter groups, a fader strip, an action row,
an inset stereo meter well and opaque caption plates. Meter levels are fixed specimen inputs,
not audio measurements. Native pointers, value arcs, captions, focus and disabled states stay live.

## New material button face

`artwork::ButtonLook` decorates the existing `Button`; it does not replace its input handling,
semantic Invoke, native Label or focus overlay. It uses an inset rectangular material well inside
a native frame. The texture strength and inset are bounded, and the native surface stays beneath
the image. High contrast/artwork-off uses vector painting. Missing/released/invalid/refused images
retain the native face, including the first frame of atlas refusal.

Known-refused images use a zero-opacity layer to preserve recovery observation without changing
fractional edges. That exceptional path has real layer/render-target work; it is not a GPU
allocation or performance guarantee. The accepted-image path adds no layer.

```cpp
// During editor setup, on the control thread, after decoding/downsampling/registering a panel.
scene.addLook("product.material-action", std::make_shared<ui::artwork::ButtonLook>(
    ui::artwork::Image{panelImageId}, ui::artwork::ButtonStyle{0.18f, 4.0f}));
button.setLook("product.material-action");
```

Do not bake captions, pointers or state into new artwork. Use the normal Button label and an opaque
Panel for adjacent labels/readouts. See [ARTWORK](../../../docs/ARTWORK.md) for loading, image ID
lifetime, renderer refusal/recovery and existing knob/fader/toggle/panel usage. The dark/light
material names describe the source artwork; a product chooses its native theme independently.

## Authoring commands

```text
python scripts/generate_material_catalog.py --manifest assets/visual-kit/v4/manifest.json --out assets/visual-kit/v4/catalog.hpp
python scripts/build_design_browser.py --through-kit 04
python scripts/build_design_browser.py --self-test
python scripts/design_asset_budget.py --kit 04
keel-material-studio --kit 04 --system luxury --out <new-output-folder>
python scripts/verify_material_kit.py --kit 04
```

Four prepared 256-square RGBA copies retain 1,048,576 CPU pixel bytes, excluding decoder/object/GPU
overhead. Crops change sampling, not retained image storage. Decode/downsample/register during
editor setup and share scene-local image/look IDs across controls. Generated pictures are not
claimed seamless. Alpha>=8 plus padding defines the cap crops; lower-alpha generation speckles
outside the measured crop are excluded by metadata only, without editing the original pixels.

`design-recipes.json` is composition planning data, not a runtime layout importer or audio binding.
The native gallery demonstrates reusable objects made from existing controls. It does not import
those JSON plans or establish arbitrary-photo contrast.

## Adoption

This extends the isolated Kit 03 source offer. It does not change shared main, framework pins,
private components, installed SDKs or plug-ins. Select one consistent reviewed source revision
and qualify the consuming editor separately. Turn `metric.artwork.enabled` off for immediate
vector appearance. See [the scoped verification](../../../docs/verification/material-kit-20261106.md).
