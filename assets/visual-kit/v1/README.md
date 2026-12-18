# Material Kit 01

Generated with OpenAI's built-in imagegen on 2026-10-12. Three transparent material knob caps and
one opaque brushed panel texture. Original generated pixels are retained unchanged. See
[prompts.json](prompts.json), [manifest.json](manifest.json), and [usage guide](../../../docs/ARTWORK.md).

Native gallery: [100%](previews/material-kit-100.png), [150%](previews/material-kit-150.png),
[200%](previews/material-kit-200.png). These are actual KEEL scene/software-renderer outputs.

The original caps have faint generated alpha noise outside the main silhouette. Measured square
crops in the manifest deliberately isolate the main body; normalized coordinates also apply to
runtime downsampled copies. No pointer, scale or label is in the artwork. Register one id per
material and share across knobs. Prepare 256-square runtime copies before painting, rather than
uploading all 1254-square originals into the default atlas.

The fixed lighting is part of the static artwork: the live vector pointer rotates, the cap does not.
Generated details are approximate material illustrations, not calibrated physical hardware models.
