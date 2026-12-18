"""Verify retained source PNGs/prompts/crops and native gallery dimensions, without editing pixels."""
from __future__ import annotations
import hashlib
import json
from pathlib import Path
import struct
import sys

def png_header(path: Path) -> tuple[int, int, int]:
    data = path.read_bytes()
    assert data[:8] == b"\x89PNG\r\n\x1a\n", f"not PNG: {path}"
    assert data[12:16] == b"IHDR", f"missing IHDR: {path}"
    width, height, depth, color = struct.unpack(">IIBB", data[16:26])
    assert depth == 8, f"expected 8-bit artwork: {path}"
    return width, height, color

def main() -> int:
    kit = Path(__file__).resolve().parents[1] / "assets/visual-kit/v1"
    manifest = json.loads((kit / "manifest.json").read_text(encoding="utf-8"))
    prompts = json.loads((kit / "prompts.json").read_text(encoding="utf-8"))
    assert len(manifest["assets"]) == 4 and len(prompts["prompts"]) == 4
    assert {a["file"] for a in manifest["assets"]} == {
        "knob-graphite-v1.png", "knob-ivory-v1.png", "knob-teal-v1.png", "panel-graphite-v1.png"
    }, "expected four distinct kit assets"
    assert {a["prompt_index"] for a in manifest["assets"]} == {0, 1, 2, 3}, "invalid/repeated prompt index"
    assert [p["asset"] for p in prompts["prompts"]] == ["graphite", "ivory", "teal", "panel"]
    assert all(p["prompt"] for p in prompts["prompts"])
    for asset in manifest["assets"]:
        assert asset["runtime_side"] == 256
        expected_role = "panel" if asset["file"].startswith("panel-") else asset["file"].split("-")[1]
        assert prompts["prompts"][asset["prompt_index"]]["asset"] == expected_role
        path = kit / asset["file"]
        data = path.read_bytes()
        assert hashlib.sha256(data).hexdigest() == asset["sha256"], f"changed original: {path}"
        w, h, color = png_header(path)
        assert [w, h] == asset["pixels"] == [1254, 1254]
        assert color == (6 if asset["transparent"] else 2), f"unexpected PNG color model: {path}"
        x, y, cw, ch = asset["crop_pixels"]
        assert x >= 0 and y >= 0 and cw > 0 and ch > 0 and x + cw <= w and y + ch <= h
        assert asset["crop_normalized"] == [x / w, y / h, cw / w, ch / h]
        print(f"OK {path.name}: {w}x{h}, SHA-256 retained, crop valid")
    for scale in (100, 150, 200):
        path = kit / "previews" / f"material-kit-{scale}.png"
        w, h, _ = png_header(path)
        assert (w, h) == (1120 * scale // 100, 824 * scale // 100)
        print(f"OK native preview {scale}%: {w}x{h}")
    print("visual kit: 4 original assets, 4 prompts, 3 native previews verified")
    return 0

if __name__ == "__main__":
    try:
        sys.exit(main())
    except (AssertionError, OSError, ValueError, KeyError) as error:
        print(f"visual kit verification FAILED: {error}", file=sys.stderr)
        sys.exit(1)
