"""Build an offline material browser from the retained v1/v2/v3/v4 source manifests.

Uses only Python's standard library. Never changes, resizes or draws source images.
Run without arguments from any directory; --self-test exercises validation/escaping.
"""
from __future__ import annotations

import argparse
import hashlib
from html import escape
import json
import math
import os
from pathlib import Path
import re
import struct
import tempfile
from urllib.parse import quote


def require(condition: bool, message: str) -> None:
    if not condition:
        raise ValueError(message)


def unique_object(pairs: list[tuple]) -> dict:
    result = {}
    for key, value in pairs:
        require(key not in result, f"duplicate JSON key: {key}")
        result[key] = value
    return result


def inline_json(value: object) -> str:
    # A JSON script data block still recognises </script>. Escape HTML delimiters,
    # and JS line separators too, before placing any manifest text in the document.
    return (json.dumps(value, ensure_ascii=False, separators=(",", ":"), allow_nan=False)
            .replace("&", "\\u0026").replace("<", "\\u003c").replace(">", "\\u003e")
            .replace("\u2028", "\\u2028").replace("\u2029", "\\u2029"))


def relative_url(source: Path, output_dir: Path) -> str:
    return quote(Path(os.path.relpath(source, output_dir)).as_posix(), safe="/.-")


def read_kit(kit_root: Path, version: int, output_dir: Path) -> list[dict]:
    directory = kit_root / f"v{version}"
    manifest = directory / "manifest.json"
    require(manifest.is_file(), f"Required Material Kit {version:02d} manifest is missing: {manifest}")
    raw = manifest.read_bytes()
    document = json.loads(raw.decode("utf-8"), object_pairs_hook=unique_object)
    require(isinstance(document, dict), f"not a manifest object: {manifest}")
    if version == 1:
        require(document.get("version") == 1, "unsupported Material Kit 01 manifest")
    else:
        require(document.get("schema") == 1 and document.get("kit") == f"material-kit-{version:02d}",
                f"unsupported Material Kit {version:02d} manifest")
    entries = document.get("assets")
    require(isinstance(entries, list) and bool(entries), f"no assets in {manifest}")
    assets, identities, filenames = [], set(), set()
    for entry in entries:
        require(isinstance(entry, dict), f"invalid asset in {manifest}")
        filename = entry.get("file")
        require(isinstance(filename, str) and re.fullmatch(r"[a-z][a-z0-9-]*\.png", filename) is not None,
                f"unsafe PNG filename in {manifest}")
        require(filename not in filenames, f"duplicate filename: {filename}")
        filenames.add(filename)
        role = entry.get("role", filename.split("-", 1)[0])
        require(role in ("knob", "panel", "thumb"), f"unsupported material role: {role}")
        identity = entry.get("id", filename.removesuffix(f"-v{version}.png"))
        require(isinstance(identity, str) and re.fullmatch(r"[a-z][a-z0-9-]*", identity) is not None,
                f"unsafe asset identity: {filename}")
        require(identity not in identities, f"duplicate asset identity: {identity}")
        identities.add(identity)
        legacy_titles = {"knob-graphite-v1.png": "Graphite alloy", "knob-ivory-v1.png": "Ivory ceramic",
                         "knob-teal-v1.png": "Teal enamel", "panel-graphite-v1.png": "Brushed graphite panel"}
        title = entry.get("title", legacy_titles.get(filename, identity.replace("-", " ").capitalize()))
        require(isinstance(title, str) and 0 < len(title) <= 512, f"invalid title: {filename}")
        source = directory / filename
        require(source.resolve().parent == directory.resolve(), f"source escapes kit: {filename}")
        payload = source.read_bytes()
        sha = entry.get("sha256")
        require(isinstance(sha, str) and re.fullmatch("[0-9a-f]{64}", sha) is not None,
                f"invalid SHA-256: {filename}")
        require(hashlib.sha256(payload).hexdigest() == sha, f"source SHA-256 mismatch: {filename}")
        require(len(payload) >= 33 and payload[:8] == b"\x89PNG\r\n\x1a\n" and
                payload[8:16] == b"\x00\x00\x00\x0dIHDR", f"invalid PNG header: {filename}")
        width, height, depth, color = struct.unpack(">IIBB", payload[16:26])
        require(0 < width <= 16384 and 0 < height <= 16384 and depth == 8,
                f"unsupported PNG geometry/depth: {filename}")
        require(entry.get("pixels") == [width, height], f"PNG dimensions differ from manifest: {filename}")
        require(type(entry.get("transparent")) is bool and color == (6 if entry["transparent"] else 2),
                f"PNG alpha/color differs from manifest: {filename}")
        crop = entry.get("crop_pixels")
        require(isinstance(crop, list) and len(crop) == 4 and all(type(v) is int for v in crop),
                f"invalid measured crop: {filename}")
        x, y, w, h = crop
        require(x >= 0 and y >= 0 and w > 0 and h > 0 and x + w <= width and y + h <= height,
                f"crop outside source: {filename}")
        normalized = [x / width, y / height, w / width, h / height]
        require(entry.get("crop_normalized") == normalized and all(math.isfinite(v) for v in normalized),
                f"normalized crop differs from measured pixels: {filename}")
        require(role != "knob" or (w == h and entry["transparent"]),
                f"knob needs a square transparent crop: {filename}")
        runtime_side = entry.get("runtime_side")
        require(type(runtime_side) is int and 1 <= runtime_side <= min(2048, width, height),
                f"invalid runtime side: {filename}")
        # Both source and output live below visual-kit; only a relative local URL is emitted.
        source_url = relative_url(source, output_dir)
        assets.append({"key": f"v{version}.{identity}", "id": identity, "title": title,
                       "kit": f"Material Kit {version:02d}", "version": version, "role": role,
                       "file": filename, "url": source_url, "pixels": [width, height],
                       "crop": crop, "normalized": normalized, "runtimeSide": runtime_side,
                       "transparent": entry["transparent"], "sha256": sha,
                       "manifestSha256": hashlib.sha256(raw).hexdigest()})
    return assets


def setup_code(asset: dict, usage: str | None = None) -> str:
    x, y, w, h = asset["crop"]
    width, height = asset["pixels"]
    crop = ", ".join(f"{v}.f / {d}.f" for v, d in zip((x, y, w, h), (width, height, width, height)))
    look, widget, style = {
        "knob": ("KnobLook", "knob", ""),
        "panel": ("PanelLook", "panel", ", ui::artwork::PanelStyle{0.18f, 8.f}"),
        "thumb": ("SliderLook", "slider", ", ui::artwork::SliderStyle{12.f, 28.f}"),
        "button": ("ButtonLook", "button", ", ui::artwork::ButtonStyle{0.18f, 4.f}"),
    }[usage or asset["role"]]
    side = asset["runtimeSide"]
    name = "product." + asset["key"] + (".button" if usage == "button" else "")
    return f'''// Editor setup on the control thread; scene and {widget} already exist.
// assetDirectory is std::filesystem::path to this material's kit directory.
// Include <keel/ui/widgets/artwork.hpp>, <keel/image/image.hpp>,
// <keel/base/path.hpp>, <filesystem>, <memory> and <utility>.
using namespace keel;
base::NonRealtime nrt;
auto assetPath = base::utf8FromPath(assetDirectory / "{asset["file"]}");
auto decoded = image::load(nrt, assetPath.c_str());
if (!decoded.ok()) {{ /* report error; keep the existing vector look */ }}
else {{
    auto small = image::downsampleRgba(nrt, decoded.value(), {side}, {side});
    if (!small.ok()) {{ /* report setup error */ }}
    else {{
        auto id = scene.images().create(std::move(small.value()));
        if (!id.ok()) {{ /* report setup error */ }}
        else {{
            ui::artwork::Image material{{id.value(), {{{crop}}}}};
            scene.addLook("{name}", std::make_shared<ui::artwork::{look}>(
                material{style}));
            {widget}.setLook("{name}");
        }}
    }}
}}
// Share the registered image/look within its scene. Never decode in paint/audio.
// Artwork is opt-in; high contrast and missing/refused images retain vector fallback.
'''


def self_test() -> None:
    """Exercise refusal and escaping with retained fixture bytes, never repository images."""
    import unittest

    class BrowserChecks(unittest.TestCase):
        def setUp(self) -> None:
            self.temp = tempfile.TemporaryDirectory(prefix="keel-browser-")
            self.root = Path(self.temp.name)
            self.kit = self.root / "v3"
            self.kit.mkdir()
            # Validation needs only the PNG header; this is not a decoder fixture.
            payload = b"\x89PNG\r\n\x1a\n\x00\x00\x00\x0dIHDR" + struct.pack(">IIBBBBB", 256, 256, 8, 6, 0, 0, 0) + b"\x00" * 4
            (self.kit / "knob-test-v3.png").write_bytes(payload)
            self.entry = {"id": "test", "role": "knob", "title": "Test", "file": "knob-test-v3.png",
                          "pixels": [256, 256], "crop_pixels": [8, 8, 240, 240],
                          "crop_normalized": [8/256, 8/256, 240/256, 240/256], "runtime_side": 256,
                          "transparent": True, "sha256": hashlib.sha256(payload).hexdigest()}

        def tearDown(self) -> None:
            self.temp.cleanup()

        def read(self, **changes) -> list[dict]:
            entry = {**self.entry, **changes}
            (self.kit / "manifest.json").write_text(json.dumps(
                {"schema": 1, "kit": "material-kit-03", "assets": [entry]}), encoding="utf-8")
            return read_kit(self.root, 3, self.kit)

        def test_measured_crop_and_relative_source(self) -> None:
            asset = self.read()[0]
            self.assertEqual(asset["url"], "knob-test-v3.png")
            self.assertIn("8.f / 256.f, 8.f / 256.f, 240.f / 256.f, 240.f / 256.f", setup_code(asset))

        def test_script_boundary_is_data(self) -> None:
            title = '</script><img src=x onerror="alert(1)">&\u2028\u2029'
            asset = self.read(title=title)[0]
            page = build_page([asset])
            data = page.split('<script id="asset-data" type="application/json">', 1)[1].split('</script>', 1)[0]
            self.assertNotIn("<", data)
            self.assertNotIn("&", data)
            self.assertEqual(json.loads(data)[0]["title"], title)
            self.assertNotIn("innerHTML", page)

        def test_filename_path_injection_refused(self) -> None:
            for filename in ("../knob-test-v3.png", "C:/file.png", "https://site/file.png", 'x".png', "a\\b.png"):
                with self.assertRaisesRegex(ValueError, "unsafe PNG filename"):
                    self.read(file=filename)

        def test_source_hash_drift_refused(self) -> None:
            with self.assertRaisesRegex(ValueError, "SHA-256 mismatch"):
                self.read(sha256="0" * 64)

        def test_crop_or_geometry_drift_refused(self) -> None:
            for changes in ({"crop_pixels": [8, 8, 256, 256]}, {"crop_normalized": [0, 0, 1, 1]},
                            {"pixels": [512, 512]}, {"runtime_side": 512}):
                with self.assertRaises(ValueError):
                    self.read(**changes)

        def test_missing_kit_refused(self) -> None:
            with self.assertRaisesRegex(ValueError, "Required Material Kit 03 manifest is missing"):
                read_kit(self.root, 3, self.kit)

        def test_unknown_role_and_duplicate_key_refused(self) -> None:
            with self.assertRaisesRegex(ValueError, "unsupported material role"):
                self.read(role="script")
            (self.kit / "manifest.json").write_text('{"schema":1,"schema":1}', encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "duplicate JSON key"):
                read_kit(self.root, 3, self.kit)

        def test_public_look_recipes(self) -> None:
            asset = self.read()[0]
            for role, look, widget in (("knob", "KnobLook", "knob"), ("panel", "PanelLook", "panel"),
                                       ("thumb", "SliderLook", "slider")):
                code = setup_code({**asset, "role": role})
                self.assertIn("ui::artwork::" + look, code)
                self.assertIn(widget + '.setLook("product.v3.test")', code)

        def test_kit04_button_recipe_keeps_distinct_look_identity(self) -> None:
            asset = {**self.read()[0], "version": 4, "role": "panel"}
            code = setup_code(asset, "button")
            self.assertIn("ui::artwork::ButtonLook", code)
            self.assertIn('button.setLook("product.v3.test.button")', code)
            page = build_page([asset])
            self.assertIn('id="usage"', page)
            self.assertIn("selected.buttonCode", page)

        def test_native_preview_link_follows_default_and_relocated_output(self) -> None:
            asset = {**self.read()[0], "version": 4, "role": "panel"}
            source = self.root / "v4" / "previews" / "material-studio-100.png"
            for output_dir, expected in (
                (self.root / "v4", "previews/material-studio-100.png"),
                (self.root / "exported" / "shelf", "../../v4/previews/material-studio-100.png"),
            ):
                page = build_page([asset], relative_url(source, output_dir))
                self.assertIn(f'href="{expected}"', page)
            encoded = relative_url(self.root / "source images" / "preview.png", self.root / "v4")
            self.assertEqual(encoded, "../source%20images/preview.png")

    result = unittest.TextTestRunner(verbosity=2).run(unittest.defaultTestLoader.loadTestsFromTestCase(BrowserChecks))
    if not result.wasSuccessful():
        raise SystemExit(1)


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit-root", type=Path, default=root / "assets" / "visual-kit")
    parser.add_argument("--through-kit", choices=("03", "04"), default="04",
                        help="latest included kit; 03 retains the previous browser output")
    parser.add_argument("--out", type=Path, help="HTML destination; defaults to the selected latest kit's browser.html")
    parser.add_argument("--self-test", action="store_true", help="run isolated validation and escaping checks only")
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    kit_root = args.kit_root.resolve()
    version = int(args.through_kit)
    destination = args.out.resolve() if args.out else kit_root / f"v{version}" / "browser.html"
    require(destination.suffix.lower() == ".html", "browser output must have an .html suffix")
    assets = [asset for kit in range(1, version + 1) for asset in read_kit(kit_root, kit, destination.parent)]
    preview_url = relative_url(kit_root / "v4" / "previews" / "material-studio-100.png", destination.parent)
    page = build_page(assets, preview_url)
    destination.parent.mkdir(parents=True, exist_ok=True)
    if not destination.is_file() or destination.read_text(encoding="utf-8") != page:
        destination.write_text(page, encoding="utf-8", newline="\n")
    print(f"design browser: {len(assets)} hash-checked source materials, offline HTML written to {destination}")
    return 0


def build_page(assets: list[dict], preview_url: str = "previews/material-studio-100.png") -> str:
    data = [{**asset, "code": setup_code(asset)} for asset in assets]
    if max(asset["version"] for asset in assets) <= 3:
        return PAGE.replace("__ASSET_DATA__", inline_json(data))
    for asset in data:
        if asset["role"] == "panel":
            asset["buttonCode"] = setup_code(asset, "button")
    page = PAGE.replace("DESIGN OBJECTS / 01–03", "DESIGN OBJECTS / 01–04")
    page = page.replace('<h3>Canonical setup recipe</h3>',
                        '<div><h3>Canonical setup recipe</h3><label for="usage">Use selected material as</label>'
                        '<select id="usage" aria-label="Material look usage"></select></div>')
    page = page.replace("byId('code').textContent=asset.code;",
                        "const usages=[asset.role,...(asset.buttonCode?['button']:[])];"
                        "byId('usage').replaceChildren(...usages.map(usage=>{const option=element('option',usage==='button'?'Native material button':usage+' material');option.value=usage;return option;}));"
                        "byId('code').textContent=asset.code;")
    page = page.replace("byId('copy').addEventListener('click',",
                        "byId('usage').addEventListener('change',()=>{byId('code').textContent=byId('usage').value==='button'?selected.buttonCode:selected.code;});\n"
                        "byId('copy').addEventListener('click',")
    page = page.replace("navigator.clipboard.writeText(selected.code)", "navigator.clipboard.writeText(byId('code').textContent)")
    page = page.replace('CSS-only studies for arranging a control surface.',
                        'CSS-only studies for arranging a control surface. '
                        f'<a href="{escape(preview_url, quote=True)}">Kit 04 native gallery</a> adds actual '
                        'material buttons, parameter strips and fixed-specimen meters.')
    page = page.replace("they do not introduce KEEL APIs", "these CSS studies do not introduce KEEL APIs")
    page = page.replace("Copy this browser with its neighbouring v1, v2 and v3 folders to retain the relative image links.",
                        "Keep the v1, v2, v3 and v4 source folders and this browser in the same relative arrangement to retain image links.")
    return page.replace("__ASSET_DATA__", inline_json(data))


PAGE = r'''<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; img-src 'self' file:; style-src 'unsafe-inline'; script-src 'unsafe-inline'; connect-src 'none'; base-uri 'none'; form-action 'none'">
<title>KEEL — Material shelf</title><style>
:root{color-scheme:dark;--page:#11191f;--surface:#1c272f;--well:#121c23;--text:#edf3ed;--muted:#aebebf;--line:#3d515b;--accent:#bce17c;--preview:88px;--shadow:0 16px 45px #0003}
*{box-sizing:border-box}body{margin:0;background:var(--page);color:var(--text);font:15px/1.5 system-ui,sans-serif}
body.light{color-scheme:light;--page:#e5e8e2;--surface:#f7f8f2;--well:#dce2d8;--text:#1a2a31;--muted:#4d636b;--line:#9fafab;--accent:#3c650b;--shadow:0 16px 45px #25351c12}
button,input,select{font:inherit;color:inherit}button,select{cursor:pointer}button:focus-visible,input:focus-visible,select:focus-visible,a:focus-visible{outline:3px solid var(--accent);outline-offset:4px}
button{border:1px solid var(--line);border-radius:8px;background:var(--surface);padding:8px 13px}button:hover{border-color:var(--accent)}button[aria-pressed=true]{border-color:var(--accent);box-shadow:inset 0 0 0 1px var(--accent)}a{color:var(--accent);text-underline-offset:3px}
.shell{max-width:1540px;margin:auto;padding:38px 38px 64px}.eyebrow{color:var(--accent);letter-spacing:.2em;font-size:11px;font-weight:750}.mast{display:flex;align-items:flex-start;justify-content:space-between;gap:22px}.brand{font-size:18px;font-weight:800;letter-spacing:.18em}.edition{font:12px ui-monospace,monospace;color:var(--muted);border:1px solid var(--line);padding:5px 10px;border-radius:30px}
h1{font-size:clamp(36px,5vw,67px);line-height:1.05;letter-spacing:-.05em;margin:28px 0 16px;font-weight:650}.intro{max-width:710px;color:var(--muted);font-size:17px;margin:0}.notice{margin:25px 0 26px;padding:12px 16px;border-left:3px solid var(--accent);background:var(--surface);color:var(--muted);font-size:13px}.notice strong{color:var(--text)}
.toolbar{display:flex;align-items:end;gap:16px;flex-wrap:wrap;padding:18px 0 24px;border-top:1px solid var(--line)}label,.field label{display:block;font-size:12px;font-weight:650;color:var(--muted);margin-bottom:6px}.search{flex:1;min-width:220px}input,select{background:var(--surface);border:1px solid var(--line);border-radius:7px;padding:10px 12px;min-height:44px}input{width:100%}.switches{display:flex;gap:6px}.switches button{min-height:44px}.workspace{display:grid;grid-template-columns:minmax(0,1fr) minmax(320px,420px);gap:28px;align-items:start}.section-head{display:flex;justify-content:space-between;align-items:baseline;gap:12px;margin-bottom:14px}h2{font-size:18px;margin:0;font-weight:650}.count{font:12px ui-monospace,monospace;color:var(--muted)}.grid{display:grid;grid-template-columns:repeat(auto-fill,minmax(178px,1fr));gap:13px}.asset{display:flex;flex-direction:column;text-align:left;padding:0;border-radius:12px;overflow:hidden;min-width:0;background:var(--surface);box-shadow:var(--shadow)}.sample{height:180px;display:flex;align-items:center;justify-content:center;position:relative;background:radial-gradient(ellipse at 50% 55%,#ffffff0b,transparent 70%),var(--well);width:100%;flex-shrink:0}.crop{position:relative;overflow:hidden;flex-shrink:0;width:var(--preview);aspect-ratio:1}.crop img{position:absolute;max-width:none;pointer-events:none}.asset .crop.panel{width:min(calc(var(--preview) * 1.4),90%)}.asset .crop.thumb{width:min(calc(var(--preview) * 1.35),90%)}.caption{border-top:1px solid var(--line);padding:12px 14px;width:100%}.caption strong{display:block;font-size:14px;font-weight:650}.tags{display:block;margin-top:5px;color:var(--muted);font-size:11px;letter-spacing:.06em;text-transform:uppercase}.kit-mark{position:absolute;left:11px;top:10px;color:var(--muted);font:10px ui-monospace,monospace}.empty{padding:40px 15px;border:1px dashed var(--line);border-radius:12px;color:var(--muted)}[hidden]{display:none!important}.detail{position:sticky;top:20px;border:1px solid var(--line);border-radius:14px;background:var(--surface);overflow:hidden;box-shadow:var(--shadow)}.detail .sample{height:270px}.detail .crop{width:190px}.detail .crop.thumb{width:250px}.detail .crop.panel{width:225px}.detail-body{padding:20px}.detail h2{font-size:24px;letter-spacing:-.03em;margin:0 0 3px}.sub{font-size:12px;color:var(--muted);margin:0 0 19px}.meta{margin:0;display:grid;grid-template-columns:76px minmax(0,1fr);gap:8px 10px;font-size:12px}.meta dt{color:var(--muted)}.meta dd{margin:0;overflow-wrap:anywhere;font-family:ui-monospace,monospace}.code-head{display:flex;align-items:center;justify-content:space-between;gap:15px;margin:22px 0 10px}.code-head h3{font-size:13px;margin:0}.code-head button{font-size:12px;padding:5px 10px}pre{margin:0;padding:14px;background:var(--well);border:1px solid var(--line);border-radius:8px;overflow:auto;max-height:390px;font:11px/1.6 ui-monospace,monospace}code{font:inherit}.footnote{font-size:12px;color:var(--muted);margin:14px 0 0}.objects{border-top:1px solid var(--line);margin-top:32px;padding-top:24px}.objects p{font-size:13px;color:var(--muted);max-width:660px}.object-row{display:grid;grid-template-columns:repeat(3,minmax(0,1fr));gap:13px;margin-top:20px}.object{border:1px solid var(--line);padding:15px;border-radius:12px;background:var(--surface)}.object .eyebrow{font-size:9px}.object h3{margin:4px 0 13px;font-size:15px}.swatch{height:55px;border:1px solid var(--line);background:linear-gradient(145deg,var(--surface),var(--well));box-shadow:inset 0 1px #ffffff12;border-radius:8px}.recess{height:55px;background:var(--well);border:1px solid var(--line);border-top:3px solid var(--line);border-radius:8px}.caption-demo{height:55px;background:var(--well);border-radius:8px;padding:9px 12px;font-size:11px;color:var(--muted)}.caption-demo b{display:block;font-size:14px;color:var(--text);font-weight:600}footer{margin-top:34px;color:var(--muted);font-size:12px;border-top:1px solid var(--line);padding-top:18px}.sr-only{position:absolute;width:1px;height:1px;overflow:hidden;clip-path:inset(50%)}
@media(max-width:1000px){.workspace{grid-template-columns:minmax(0,1fr)}.detail{position:static}.detail .sample{height:250px}.detail-body{display:grid;grid-template-columns:1fr 1fr;gap:0 22px}.detail-heading,.meta{grid-column:1}.code-section{grid-column:2;grid-row:1/span 3}.code-head{margin-top:0}.footnote{grid-column:1/-1}}
@media(max-width:600px){.shell{padding:24px 18px 40px}.mast{align-items:center}.edition{font-size:10px}h1{margin-top:26px}.toolbar{gap:12px}.search{flex-basis:100%}.grid{grid-template-columns:repeat(2,minmax(0,1fr));gap:10px}.sample{height:164px}.caption{padding:10px}.caption strong{font-size:12px}.detail-body{display:block}.code-head{margin-top:20px}.object-row{grid-template-columns:1fr}.object{display:grid;grid-template-columns:1fr 1fr;column-gap:15px}.object .eyebrow,.object h3{grid-column:1}.object .swatch,.object .recess,.object .caption-demo{grid-column:2;grid-row:1/span 2}}
</style></head><body><main class="shell">
<div class="mast"><div class="brand">KEEL<span class="sr-only"> material designer</span></div><div class="edition">DESIGN OBJECTS / 01–03</div></div>
<h1>Material shelf.</h1><p class="intro">Tactile caps, quiet surfaces and small details for expressive audio editors. Choose a material, inspect the measured crop, take its setup recipe.</p>
<p class="notice"><strong>Browser specimens.</strong> These are static source-image crops on CSS surfaces, not KEEL widget renders. Native software previews and their verification limits remain in each kit’s preview folder.</p>
<div class="toolbar"><div class="search"><label for="search">Search material, role or filename</label><input id="search" type="search" placeholder="Try copper, panel, ceramic…" autocomplete="off"></div>
<div class="field"><label for="role">Role</label><select id="role"><option value="all">All materials</option><option value="knob">Knob cap</option><option value="panel">Panel</option><option value="thumb">Slider thumb</option></select></div>
<div class="field"><label for="size">Shelf specimen width</label><select id="size"><option value="48">48 px</option><option value="88" selected>88 px</option><option value="128">128 px</option></select></div>
<div class="field"><span id="surface-label" class="sr-only">Preview surface</span><label>Preview surface</label><div class="switches" role="group" aria-labelledby="surface-label"><button id="dark" aria-pressed="true">Dark</button><button id="light" aria-pressed="false">Light</button></div></div></div>
<div class="workspace"><section aria-labelledby="shelf-title"><div class="section-head"><h2 id="shelf-title">Source collection</h2><span class="count" id="count" role="status" aria-live="polite"></span></div><div class="grid" id="grid"></div><p class="empty" id="empty" hidden>No matching materials. Adjust the search or role.</p>
<section class="objects" aria-labelledby="objects-title"><h2 id="objects-title">Composition objects</h2><p>CSS-only studies for arranging a control surface. They illustrate spacing and hierarchy; they do not introduce KEEL APIs or establish contrast for a product.</p><div class="object-row">
<div class="object"><div class="eyebrow">01 / SURFACE</div><h3>Framed material well</h3><div class="swatch" aria-hidden="true"></div></div>
<div class="object"><div class="eyebrow">02 / DEPTH</div><h3>Recessed grouping</h3><div class="recess" aria-hidden="true"></div></div>
<div class="object"><div class="eyebrow">03 / TYPE</div><h3>Opaque caption plate</h3><div class="caption-demo" aria-hidden="true">PARAMETER<b>Native value</b></div></div>
</div></section></section>
<aside class="detail" aria-labelledby="detail-title"><div class="sample" id="detail-sample"></div><div class="detail-body"><div class="detail-heading"><div class="eyebrow">SELECTED MATERIAL</div><h2 id="detail-title"></h2><p class="sub" id="detail-sub"></p></div><dl class="meta" id="meta"></dl><div class="code-section"><div class="code-head"><h3>Canonical setup recipe</h3><button id="copy" type="button">Copy code</button></div><pre tabindex="0" aria-label="C plus plus setup recipe"><code id="code"></code></pre><p class="sr-only" id="copy-status" role="status"></p></div><p class="footnote">Decode, downsample and register during editor setup on the control thread. Keep source PNGs unchanged. Real input, focus, gestures and semantics remain with the native widget.</p></div></aside></div>
<footer>Local and offline. Source SHA-256 and PNG geometry are checked when this file is generated. Hashes describe that generation snapshot. Copy this browser with its neighbouring v1, v2 and v3 folders to retain the relative image links.</footer>
</main><script id="asset-data" type="application/json">__ASSET_DATA__</script>
<script>
'use strict';
const assets=JSON.parse(document.getElementById('asset-data').textContent);
const byId=id=>document.getElementById(id);
let selected=assets[0];
function element(tag,text,classes){const node=document.createElement(tag);if(text!==undefined)node.textContent=text;if(classes)node.className=classes;return node;}
function crop(asset){const wrap=element('span',undefined,'crop '+asset.role);const img=element('img');const [x,y,w,h]=asset.crop;const [iw,ih]=asset.pixels;wrap.style.aspectRatio=String(w/h);img.src=asset.url;img.alt='';img.style.width=(iw/w*100)+'%';img.style.height=(ih/h*100)+'%';img.style.left=(-x/w*100)+'%';img.style.top=(-y/h*100)+'%';wrap.append(img);return wrap;}
function meta(name,value){const term=element('dt',name);const description=element('dd');if(value instanceof Node)description.append(value);else description.textContent=value;byId('meta').append(term,description);}
function select(asset,announce=false){selected=asset;byId('detail-title').textContent=asset.title;byId('detail-sub').textContent=asset.kit+' · '+asset.role+' · '+(asset.transparent?'transparent source':'opaque source');byId('detail-sample').replaceChildren(crop(asset));byId('meta').replaceChildren();const link=element('a',asset.file);link.href=asset.url;link.target='_blank';link.rel='noopener';meta('Source',link);meta('Pixels',asset.pixels.join(' × '));meta('Crop px',asset.crop.join(', '));meta('Crop 0–1',asset.normalized.map(v=>v.toPrecision(10)).join(', '));meta('Runtime',asset.runtimeSide+' × '+asset.runtimeSide+' RGBA');meta('SHA-256',asset.sha256);meta('Manifest',asset.manifestSha256);byId('code').textContent=asset.code;byId('grid').querySelectorAll('button').forEach(button=>button.setAttribute('aria-pressed',String(button.dataset.key===asset.key)));if(announce)byId('copy-status').textContent=asset.title+' selected. Setup recipe updated.';}
function matches(asset,query,role){const aliases=asset.role==='thumb'?'slider fader thumb':asset.role==='knob'?'knob cap dial':'panel texture surface';const haystack=[asset.title,asset.id,asset.file,asset.role,asset.kit,aliases].join(' ').toLocaleLowerCase();return(role==='all'||asset.role===role)&&query.split(/\s+/).filter(Boolean).every(word=>haystack.includes(word));}
function render(){const query=byId('search').value.trim().toLocaleLowerCase();const role=byId('role').value;const visible=assets.filter(asset=>matches(asset,query,role));const fragment=document.createDocumentFragment();for(const asset of visible){const button=element('button',undefined,'asset');button.type='button';button.dataset.key=asset.key;button.setAttribute('aria-pressed',String(asset.key===selected.key));button.setAttribute('aria-label',asset.title+', '+asset.role+', '+asset.kit);const sample=element('span',undefined,'sample');sample.append(element('span','KIT '+String(asset.version).padStart(2,'0'),'kit-mark'),crop(asset));const caption=element('span',undefined,'caption');caption.append(element('strong',asset.title),element('span',asset.role+' / '+asset.id,'tags'));button.append(sample,caption);button.addEventListener('click',()=>select(asset,true));fragment.append(button);}byId('grid').replaceChildren(fragment);byId('empty').hidden=visible.length!==0;byId('count').textContent=visible.length+' of '+assets.length+' materials';}
byId('search').addEventListener('input',render);byId('role').addEventListener('change',render);byId('size').addEventListener('change',()=>document.documentElement.style.setProperty('--preview',byId('size').value+'px'));
for(const mode of ['dark','light'])byId(mode).addEventListener('click',()=>{document.body.classList.toggle('light',mode==='light');for(const item of ['dark','light'])byId(item).setAttribute('aria-pressed',String(item===mode));});
byId('copy').addEventListener('click',async()=>{try{await navigator.clipboard.writeText(selected.code);byId('copy-status').textContent='Setup recipe copied.';}catch{const range=document.createRange();range.selectNodeContents(byId('code'));const selection=window.getSelection();selection.removeAllRanges();selection.addRange(range);byId('copy-status').textContent='Setup recipe selected. Press Control C to copy.';}});
render();select(selected);
</script></body></html>
'''


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (ValueError, OSError, json.JSONDecodeError) as error:
        raise SystemExit(f"design browser refused: {error}") from error
