# Material Kit 02

Six original generated materials extend Material Kit 01: copper/charcoal, frosted amethyst and
satin cobalt knob caps, midnight brushed and ivory fiber panel textures, and a graphite/chrome
fader thumb. Original PNG bytes are retained. Actual transparency, source dimensions and crops
were inspected; no value indicator or text is baked into a knob cap.

`manifest.json` records stable material IDs, source SHA-256, role, source crop and runtime size.
`prompts.json` retains the exact six generation prompts and source paths. `catalog.hpp` is a
generated set of setup recipes, not pixel storage or persistent scene IDs. Regenerate it with
`scripts/generate_material_catalog.py`; its guard rejects changed PNG bytes, invalid roles/order,
escaping filenames, invalid crops and optimized Python that would skip assertions.

The six images are decoded and reduced before registration. Six 256-square runtime copies retain
1.5 MiB of CPU pixels together; every control sharing a material shares its scene-local image ID.
Original textures have 1254-square resolution. Do not register all originals in the default atlas.

The `previews` directory holds actual KEEL scene/software-renderer output at 100%, 150% and 200%,
with a second high-contrast set. The studio uses ordinary Knob, Slider, Toggle, Button and Panel
objects. See [the artwork guide](../../../docs/ARTWORK.md) for integration and qualification limits.
This is opt-in framework source and artwork; integrating plugins must register looks and rebuild.
