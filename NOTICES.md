# Third-party notices

Keel itself is licensed under the GNU General Public License v3 (`LICENSE`), or under a commercial licence from Cardelli Plugins (`COMMERCIAL.md`). This file covers the third-party components vendored
under `third_party/`, each of which remains under its own licence and carries its own attribution
requirement. It is generated from `third_party/*/MANIFEST.json` by `scripts/sbom.py`, so it cannot
drift from what is actually vendored — a notices file that disagrees with the binary is a licence
breach found by somebody else.

"Ships" means the component's code is compiled into a product binary. A component that only builds
test executables is listed for completeness; its licence imposes no obligation on a shipped product.

Full licence texts are in the repository at the path each entry names.


## Catch2 3.7.1

- Licence: BSL-1.0 (test executables only)
- Upstream: https://github.com/catchorg/Catch2
- Licence text: `third_party/catch2/LICENSE.txt`
- Used by: test executables only (ported Substrate tests); never linked into shipped products

## clap 1.2.10

- Licence: MIT (ships in products)
- Upstream: https://github.com/free-audio/clap
- Licence text: `third_party/clap/LICENSE`
- Used by: formats/clap (the adapter) and .clap bundle targets; the C ABI headers only, no helper libraries

## dr_libs dr_flac 0.13.4 (mackron/dr_libs commit dfe8377631000664666519fdb83da193fd8037f4, 2026-08-31)

- Licence: Public domain (Unlicense) or MIT No Attribution, at the user's choice; Keel uses the MIT-0 option (ships in products)
- Upstream: https://github.com/mackron/dr_libs
- Licence text: `third_party/dr_libs/LICENSE`
- Used by: keel/audiofile (FLAC decoding behind keel::audiofile; WAVE and AIFF are parsed by Keel's own code). Size limits are enforced by keel::audiofile before any decode, and tests/fuzz/fuzz_audiofile.cpp covers this decoder.

## freetype 2.14.3

- Licence: FreeType License (FTL) (ships in products)
- Upstream: https://freetype.org (mirror https://github.com/freetype/freetype)
- Licence text: `third_party/freetype/LICENSE.TXT`
- Used by: keel/ui/text (glyph rasterisation behind GlyphRasterizer; private)

## harfbuzz 14.4.0

- Licence: MIT-style (Old MIT) (ships in products)
- Upstream: https://github.com/harfbuzz/harfbuzz
- Licence text: `third_party/harfbuzz/COPYING`
- Used by: keel/ui/text (shaping behind TextShaper; private); compiled from src/harfbuzz.cc with no platform integrations

## inter 4.1

- Licence: SIL Open Font License 1.1 (ships in products)
- Upstream: https://github.com/rsms/inter
- Licence text: `third_party/inter/LICENSE.txt`
- Used by: keel/ui/text default face (embedded into the binary by scripts/embed_binary.py); products may ship their own fonts

## stb stb_image 2.30, stb_image_write 1.16 (nothings/stb commit 2c980bb59875b0d32144a71867fbdebb2f77cd20, 2026-08-02)

- Licence: MIT (dual-licensed with public domain; Keel uses the MIT option) (ships in products)
- Upstream: https://github.com/nothings/stb
- Licence text: `third_party/stb/LICENSE`
- Used by: keel/image (PNG, JPEG, BMP, TGA, GIF, PSD, PNM decoding and PNG encoding behind keel::image); size limits are enforced by keel::image before any decode

## vst3_pluginterfaces 3.8.1 (build 84)

- Licence: MIT (ships in products)
- Upstream: https://github.com/steinbergmedia/vst3_pluginterfaces
- Licence text: `third_party/vst3/pluginterfaces/LICENSE.txt`
- Used by: formats/vst3 (the adapter) and .vst3 bundle targets; the interface headers plus the four base translation units (FUID, core interface ids, string helpers), never the SDK's helper library

## yyjson 0.12.0

- Licence: MIT (ships in products)
- Upstream: https://github.com/ibireme/yyjson
- Licence text: `third_party/yyjson/LICENSE`
- Used by: keel::state JSON codec (behind state/json_codec.hpp); compiled as C into keel_yyjson
