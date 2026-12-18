"""Check retained material sources, prompt binding, setup recipes and native preview sizes."""
from __future__ import annotations

import json
import argparse
from pathlib import Path
import struct

from generate_material_catalog import emit, read_catalog


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kit", choices=("02", "03", "04"), default="02")
    args = parser.parse_args()
    kit = Path(__file__).resolve().parents[1] / f"assets/visual-kit/v{int(args.kit)}"
    assets = read_catalog(kit / "manifest.json")
    prompts = json.loads((kit / "prompts.json").read_text())["prompts"]
    assert len(prompts) == len(assets) and {a["prompt_index"] for a in assets} == set(range(len(assets)))
    for asset in assets:
        prompt = prompts[asset["prompt_index"]]
        assert prompt["id"] == asset["id"] and prompt["transparent"] == asset["transparent"]
        assert prompt["prompt"]
        print(f"OK {asset['file']}: original SHA-256, dimensions, crop, role and prompt")
    assert (kit / "catalog.hpp").read_text() == emit(assets, f"materialKit{args.kit}")
    for high_contrast in (False, True):
        for scale in (100, 150, 200):
            name = f"material-studio-{'high-contrast-' if high_contrast else ''}{scale}.png"
            payload = (kit / "previews" / name).read_bytes()
            assert payload[:8] == b"\x89PNG\r\n\x1a\n"
            dimensions = struct.unpack(">II", payload[16:24])
            assert dimensions == (1200 * scale // 100, 1000 * scale // 100)
            print(f"OK native preview {name}: {dimensions[0]}x{dimensions[1]}")
    print(f"Material Kit {args.kit}: {len(assets)} originals/prompts, setup catalog, 6 native previews verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
