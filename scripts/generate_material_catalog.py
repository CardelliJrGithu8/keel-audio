"""Compile a retained material manifest into setup-time C++ asset recipes; no pixel editing."""
from __future__ import annotations

import argparse
import hashlib
import json
import math
from pathlib import Path
import re
import struct

if not __debug__:
    raise RuntimeError("Material manifest validation requires Python without -O/PYTHONOPTIMIZE")


def read_catalog(manifest: Path) -> list[dict]:
    document = json.loads(manifest.read_text(encoding="utf-8"))
    assert document["schema"] == 1
    contracts = {
        "material-kit-02": ("materialKit02", [
            ("copper", "knob"), ("amethyst", "knob"), ("cobalt", "knob"),
            ("midnight", "panel"), ("ivory", "panel"), ("thumb", "thumb"),
        ]),
        "material-kit-03": ("materialKit03", [
            ("titanium", "knob"), ("walnut", "knob"), ("amber", "knob"), ("aurora", "panel"),
        ]),
        "material-kit-04": ("materialKit04", [
            ("jade", "knob"), ("ruby", "knob"), ("nocturne", "panel"), ("chalk", "panel"),
        ]),
    }
    assert document["kit"] in contracts, "unknown material kit"
    namespace, identities = contracts[document["kit"]]
    assert document.get("namespace", namespace) == namespace, "kit namespace mismatch"
    assets = document["assets"]
    assert [(a["id"], a["role"]) for a in assets] == identities, \
        "stable material IDs and recipe ordering are part of the kit contract"
    ids: set[str] = set()
    files: set[str] = set()
    for asset in assets:
        identity, filename = asset["id"], asset["file"]
        assert re.fullmatch(r"[a-z][a-z0-9-]*", identity) and identity not in ids
        assert re.fullmatch(r"[a-z][a-z0-9-]*\.png", filename) and filename not in files
        ids.add(identity)
        files.add(filename)
        assert asset["role"] in ("knob", "panel", "thumb")
        assert isinstance(asset["title"], str) and asset["title"]
        assert asset["runtime_side"] == 256
        payload = (manifest.parent / filename).read_bytes()
        assert hashlib.sha256(payload).hexdigest() == asset["sha256"], filename
        assert payload[:8] == b"\x89PNG\r\n\x1a\n" and payload[12:16] == b"IHDR"
        width, height, depth, color = struct.unpack(">IIBB", payload[16:26])
        assert depth == 8 and [width, height] == asset["pixels"]
        assert color == (6 if asset["transparent"] else 2), filename
        x, y, w, h = asset["crop_pixels"]
        assert all(isinstance(n, int) for n in (x, y, w, h))
        assert x >= 0 and y >= 0 and w > 0 and h > 0 and x + w <= width and y + h <= height
        expected = [x / width, y / height, w / width, h / height]
        assert asset["crop_normalized"] == expected and all(math.isfinite(n) for n in expected)
        if asset["role"] == "knob":
            assert w == h and asset["transparent"], "knob recipes need square transparent crops"
    return assets


def cpp_string(value: str) -> str:
    # UTF-8 bytes are escaped separately: source encoding cannot change a catalog title.
    return '"' + "".join(f"\\{b:03o}" for b in value.encode("utf-8")) + '"'


def emit(assets: list[dict], namespace: str = "materialKit02") -> str:
    assert namespace in ("materialKit02", "materialKit03", "materialKit04"), "unknown catalog namespace"
    number = namespace[-2:]
    lines = [
        f"// Generated from the hash-checked Material Kit {number} manifest. Do not edit.",
        "#pragma once", "#include <keel/ui/widgets/artwork.hpp>",
        "#include <array>", "#include <cstdint>", "#include <string_view>",
        f"namespace keel::ui::{namespace} {{",
        "struct Asset { std::string_view id, file, title, role; Rect crop; std::uint32_t runtimeSide; };",
        f"inline constexpr std::array<Asset, {len(assets)}> assets{{{{",
    ]
    for asset in assets:
        strings = ", ".join(cpp_string(asset[key]) for key in ("id", "file", "title", "role"))
        crop = ", ".join(f"{value:.9f}f" for value in asset["crop_normalized"])
        lines.append(f"    {{{strings}, {{{crop}}}, 256u}},")
    lines += ["}};", f"}} // namespace keel::ui::{namespace}", ""]
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    assets = read_catalog(args.manifest)
    document = json.loads(args.manifest.read_text(encoding="utf-8"))
    namespace = {"material-kit-02": "materialKit02", "material-kit-03": "materialKit03",
                 "material-kit-04": "materialKit04"}[document["kit"]]
    text = emit(assets, namespace)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    if not args.out.is_file() or args.out.read_text(encoding="utf-8") != text:
        args.out.write_text(text, encoding="utf-8", newline="\n")
    print(f"material catalog: {len(assets)} hash-checked setup recipes generated ({namespace})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
