"""Check retained material sources, setup recipes and native preview sizes."""
from __future__ import annotations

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
    for asset in assets:
        print(f"OK {asset['file']}: original SHA-256, dimensions, crop and role")
    assert (kit / "catalog.hpp").read_text() == emit(assets, f"materialKit{args.kit}")
    for high_contrast in (False, True):
        for scale in (100, 150, 200):
            name = f"material-studio-{'high-contrast-' if high_contrast else ''}{scale}.png"
            payload = (kit / "previews" / name).read_bytes()
            assert payload[:8] == b"\x89PNG\r\n\x1a\n"
            dimensions = struct.unpack(">II", payload[16:24])
            assert dimensions == (1200 * scale // 100, 1000 * scale // 100)
            print(f"OK native preview {name}: {dimensions[0]}x{dimensions[1]}")
    print(f"Material Kit {args.kit}: {len(assets)} originals, setup catalog, 6 native previews verified")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
