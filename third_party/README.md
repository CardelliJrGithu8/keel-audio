# Third-party code

Every directory here is a vendored, pinned dependency with a `MANIFEST.json` (version, source
archive, SHA-256, licence, removed directories, local patches) and its upstream licence file.
Policy and register: [docs/DEPENDENCIES.md](../docs/DEPENDENCIES.md). Upgrades go through
`scripts/update_third_party.py` (planned) so that the manifest and the checksum change together.

| Directory | Version | Licence | Used by |
|---|---|---|---|
| `catch2/` | 3.7.1 | BSL-1.0 | test executables only |
| `yyjson/` | 0.12.0 | MIT | `keel::state` JSON codec (private to `keel/state/src/json_codec.cpp`) |
| `clap/` | 1.2.10 | MIT | `formats/clap` and `.clap` bundle targets (C ABI headers only; `include/clap` and the licence kept) |
| `stb/` | stb_image 2.30, stb_image_write 1.16 | MIT (dual with public domain) | `keel::image` codecs (private to `keel/image/src/codec.cpp`; `keel_stb_impl.c` is Keel's implementation unit) |
| `dr_libs/` | dr_flac 0.13.4 | Unlicense / MIT-0 | `keel::audiofile` FLAC decoding (private to `keel/audiofile/src/flac.cpp`; `keel_dr_flac_impl.c` is Keel's implementation unit) |
| `freetype/` | 2.14.3 | FreeType Licence | `keel::ui_text` glyph rasterisation (private); module sources only, Keel's configuration under `keel/` |
| `harfbuzz/` | 14.4.0 | MIT-style | `keel::ui_text` shaping (private); the amalgamated source, no platform bindings |
| `inter/` | 4.1 (InterVariable.ttf) | SIL OFL 1.1 | the default UI face, embedded at build time by `scripts/embed_binary.py` |
| `vst3/` | pluginterfaces 3.8.1 (build 84) | MIT | `formats/vst3` and `.vst3` bundle targets (interface headers and the four base translation units; no SDK helper library) |
