# Material Kit 03

Three generated cap materials — Titanium / champagne, Walnut / ebony and Smoked amber glass —
plus an Aurora brushed panel sheet. All four original PNGs are retained unchanged. They are
decorative materials for the existing native KEEL artwork looks, not controls with baked state.

Open [browser.html](browser.html) for the offline, searchable shelf of all 14 materials from
Kits 01–03. It provides measured source crops, dark/light specimens, three shelf sizes, hashes
and C++ setup recipes. These browser/CSS specimens are distinct from native widget previews.
Browser rendering/interaction was not verified: the automation browser refused local-file URLs.
The eight browser validation/refusal checks and actual-source search logic passed.

## Native previews

- [Luxury](previews/material-studio-100.png)
- [Laboratory](previews/laboratory/material-studio-100.png)
- [Classic](previews/classic/material-studio-100.png)

Each has 100/150/200% scale and high-contrast variants: 18 PNGs in total. These are actual
KEEL Scene/widgets/software-renderer outputs. The gallery reuses the Kit 02 ivory panel and fader;
its six registered 256-square images retain 1,572,864 CPU pixel bytes. Normal frames record 32
bitmap draws, high contrast records zero, and every recorded frame has zero atlas refusals.
This does not establish native-window/GPU, physical input, DAW or arbitrary-photo contrast.

## Setup and authoring

Use the existing `artwork::KnobLook`, `PanelLook`, `SliderLook` and `ToggleLook`. Decode,
prepare and register during editor setup, share scene-local image/look IDs, then select the look
on native widgets. The cap stays still under fixed lighting; KEEL draws its real pointer and
origin/value arc. High contrast and unavailable/refused images retain native vector fallback.
No new framework runtime classes or runtime dependencies are introduced by this kit.

`catalog.hpp` is generated from hash-checked `manifest.json`. Kit 02 retains its namespace,
stable six identities and byte-identical generated output; Kit 03 uses `materialKit03`.
`prompts.json` contains the exact built-in image_gen prompts. `inspection.json` records alpha
measurements. The source crops enclose alpha>=8 bounds plus 8px padding; generation speckles
with very low alpha outside those crops are excluded by metadata, without editing PNG pixels.
The panel is not claimed to tile seamlessly.

`design-recipes.json` provides three composition plans using existing Luxury, Laboratory and
Classic systems. They reserve header and opaque text regions and specify native control positions.
They are planning data, not a new runtime JSON layout importer or approved product designs.
Private Cardelli header/keyboard code is neither copied nor imported into public KEEL.

From the offer checkout, the authoring commands are:

```text
python scripts/build_design_browser.py
python scripts/build_design_browser.py --self-test
python scripts/design_asset_budget.py
python scripts/generate_material_catalog.py --manifest assets/visual-kit/v3/manifest.json --out assets/visual-kit/v3/catalog.hpp
python scripts/verify_material_kit.py --kit 03
keel-material-studio --kit 03 --system laboratory --out <new-output-folder>
```

The preflight reports full-image storage and crop sampling at requested control sizes/scales.
Four prepared images retain 1,048,576 RGBA bytes; four full decoded originals would retain
25,160,256 bytes if held together. These estimates exclude object/decoder/GPU overhead.
Cropping does not reduce registered storage. Atlas side/count/area checks are necessary
estimates, not proof of packing, residency, sharpness or contrast. Resolution warnings are
separate from configured storage-limit failures. Exit codes: 0 within configured limits,
1 budget exceeded, 2 invalid input. CLI values and local paths are validated before output.

## Verification and adoption

See [the scoped qualification](../../../docs/verification/material-kit-20261016.md).
The source offer is isolated on `codex/visual-assets-20261016`, based on Kit 02, and is not
promoted to shared main, an SDK or any installed plugin. Use a single consistent reviewed
framework revision in a consumer and qualify that consumer separately. Existing material offers,
consumer pins, product code and installed plugins remain unchanged.
