#!/usr/bin/env python3
"""Generates a CycloneDX 1.6 software bill of materials from the vendored dependency manifests.

The manifests under `third_party/<name>/MANIFEST.json` already record everything a bill of materials
needs - name, version, licence, upstream, source archive and its SHA-256 - because the dependency
policy (docs/DEPENDENCIES.md) has required them since the first vendored library. This turns that
into the format a customer's security review asks for, rather than keeping a second list that can
disagree with the first.

`ships` in each manifest says whether the component's code ends up inside a product binary. It
becomes the CycloneDX scope: `required` for what ships, `excluded` for what only builds tests. A
reader assessing licence obligations needs that distinction and cannot infer it from the file tree.

The same manifests produce NOTICES.md, the attribution file every one of those licences requires a
distributed product to carry. Generating both from one source is the point: a notices file that has
drifted from what actually ships is a licence breach waiting to be found by somebody else.

Usage: sbom.py --root <repo> [--out <file>] [--notices <file>] [--check]
  --check   regenerate and compare with the files on disk; exit 1 if they differ
Exit codes: 0 written or matching, 1 --check mismatch, 2 the manifests could not be read.
"""
import argparse
import datetime
import json
import pathlib
import sys

SPEC_VERSION = "1.6"


def component(manifest: dict) -> dict:
    """One CycloneDX component from one dependency manifest."""
    entry: dict = {
        "type": "library",
        "name": manifest["name"],
        "version": str(manifest.get("version", "")),
        "scope": "required" if manifest.get("ships", True) else "excluded",
    }
    if manifest.get("used_by"):
        entry["description"] = manifest["used_by"]
    licence = manifest.get("license")
    if licence:
        # A licence field that is a choice ("public domain (Unlicense) or MIT-0") is not an SPDX
        # expression, so it travels as a name rather than as an id we would be asserting falsely.
        entry["licenses"] = [{"license": {"name": licence}}]
    references = []
    if manifest.get("source"):
        reference = {"type": "distribution", "url": manifest["source"]}
        if manifest.get("sha256"):
            reference["hashes"] = [{"alg": "SHA-256", "content": manifest["sha256"]}]
        references.append(reference)
    if manifest.get("upstream"):
        references.append({"type": "website", "url": manifest["upstream"]})
    if references:
        entry["externalReferences"] = references
    properties = []
    if manifest.get("vendored"):
        properties.append({"name": "keel:vendored", "value": str(manifest["vendored"])})
    if manifest.get("patches") is not None:
        patches = manifest["patches"]
        properties.append({"name": "keel:patched", "value": "true" if patches else "false"})
    if properties:
        entry["properties"] = properties
    return entry


def copyright_notice(root: pathlib.Path) -> tuple[str, str] | None:
    """LICENSE's copyright line and the holder it names, so the bill of materials cannot drift from it.

    None while that line still carries the bracketed placeholder: a supplier field naming nobody, or
    naming the placeholder's own words, would be asserting a party the owner never named."""
    import re
    try:
        text = (root / "LICENSE").read_text(encoding="utf-8")
    except OSError:
        return None
    match = re.search(r"^(Copyright \(c\) \d{4} (.+?))\s*$", text, re.MULTILINE)
    if not match or "[" in match.group(2):
        return None
    return match.group(1), match.group(2)


def build(root: pathlib.Path, version: str) -> tuple[dict, list[dict]]:
    paths = sorted((root / "third_party").glob("*/MANIFEST.json"))
    if not paths:
        raise FileNotFoundError("no third_party/*/MANIFEST.json found")
    components = []
    manifests = []
    for path in paths:
        try:
            manifest = json.loads(path.read_text(encoding="utf-8"))
            manifest["_dir"] = path.parent.name
            manifests.append(manifest)
            components.append(component(manifest))
        except (OSError, ValueError, KeyError) as error:
            raise ValueError(f"{path}: {error}") from error
    components.sort(key=lambda c: c["name"].lower())
    framework: dict = {
        "type": "framework",
        "name": "Keel",
        "version": version,
        # Dual-licensed: LicenseRef-Cardelli-Noncommercial-1.0 (LICENSE) or a commercial licence (COMMERCIAL.md).
        "licenses": [{"expression": "LicenseRef-Cardelli-Noncommercial-1.0 OR LicenseRef-Cardelli-Commercial"}],
        "supplier": {"name": "Cardelli Plugins"},
    }
    notice = copyright_notice(root)
    if notice:
        framework["supplier"] = {"name": notice[1]}
        framework["copyright"] = notice[0]
    return {
        "bomFormat": "CycloneDX",
        "specVersion": SPEC_VERSION,
        "version": 1,
        "metadata": {
            # No timestamp: a bill of materials that changes on every run cannot be checked in CI,
            # and the vendoring dates on each component carry the information a reader wants.
            "component": framework,
            "tools": {"components": [{"type": "application", "name": "keel scripts/sbom.py"}]},
        },
        "components": components,
    }, manifests


NOTICES_HEADER = """# Third-party notices

Keel itself is licensed under the GNU General Public License v3 (`LICENSE`), or under a commercial licence from Cardelli Plugins (`COMMERCIAL.md`). This file covers the third-party components vendored
under `third_party/`, each of which remains under its own licence and carries its own attribution
requirement. It is generated from `third_party/*/MANIFEST.json` by `scripts/sbom.py`, so it cannot
drift from what is actually vendored — a notices file that disagrees with the binary is a licence
breach found by somebody else.

"Ships" means the component's code is compiled into a product binary. A component that only builds
test executables is listed for completeness; its licence imposes no obligation on a shipped product.

Full licence texts are in the repository at the path each entry names.

"""


def notices(manifests: list[dict]) -> str:
    lines = [NOTICES_HEADER]
    for manifest in sorted(manifests, key=lambda m: m["name"].lower()):
        ships = "ships in products" if manifest.get("ships", True) else "test executables only"
        lines.append(f"## {manifest['name']} {manifest.get('version', '')}".rstrip())
        lines.append("")
        lines.append(f"- Licence: {manifest.get('license', 'unknown')} ({ships})")
        if manifest.get("upstream"):
            lines.append(f"- Upstream: {manifest['upstream']}")
        licence_file = manifest.get("license_file")
        if licence_file:
            directory = manifest.get("_dir", manifest["name"])
            lines.append(f"- Licence text: `third_party/{directory}/{licence_file}`")
        if manifest.get("used_by"):
            lines.append(f"- Used by: {manifest['used_by']}")
        lines.append("")
    return "\n".join(lines)


def framework_version(root: pathlib.Path) -> str:
    """Keel's version, from the one place that declares it, so the bill of materials cannot drift.

    That place is keel/base/platform.hpp: the root CMakeLists.txt parses the same three macros to
    give project() its VERSION (docs/SDK.md, Compatibility). Reading project() instead would read a
    value derived from here, one substitution later.
    """
    import re
    header = root / "keel" / "base" / "include" / "keel" / "base" / "platform.hpp"
    try:
        text = header.read_text(encoding="utf-8")
    except OSError:
        raise SystemExit(f"sbom: cannot read {header}, which is where Keel's version is declared")
    parts = [re.findall(rf"^#define[ \t]+KEEL_VERSION_{p}[ \t]+([0-9]+)[ \t]*$", text, re.MULTILINE)
             for p in ("MAJOR", "MINOR", "PATCH")]
    if not all(len(found) == 1 for found in parts):
        raise SystemExit(f"sbom: {header} must define KEEL_VERSION_MAJOR, MINOR and PATCH exactly once each")
    return ".".join(found[0] for found in parts)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True)
    parser.add_argument("--out", default="sbom.cdx.json")
    parser.add_argument("--notices", default="NOTICES.md")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    root = pathlib.Path(args.root)
    try:
        document, manifests = build(root, framework_version(root))
    except (FileNotFoundError, ValueError) as error:
        print(f"sbom: {error}")
        return 2

    def resolve(name: str) -> pathlib.Path:
        candidate = pathlib.Path(name)
        return candidate if candidate.is_absolute() else root / name

    wanted = {
        resolve(args.out): json.dumps(document, indent=2, ensure_ascii=False) + "\n",
        resolve(args.notices): notices(manifests),
    }
    if args.check:
        # A notices file that points at a licence text which is not there is worth less than none:
        # it is the file a customer's legal review opens first. One manifest had prose in this
        # field, so the path never resolved and nobody noticed until the notices were generated.
        for manifest in manifests:
            licence_file = manifest.get("license_file")
            if not licence_file:
                print(f"sbom: third_party/{manifest['_dir']}/MANIFEST.json has no license_file")
                return 1
            if not (root / "third_party" / manifest["_dir"] / licence_file).is_file():
                print(
                    f"sbom: third_party/{manifest['_dir']}/{licence_file} does not exist, but "
                    f"NOTICES.md points at it"
                )
                return 1
        for path, rendered in wanted.items():
            try:
                existing = path.read_text(encoding="utf-8")
            except OSError:
                print(f"sbom: {path.name} is missing; run scripts/sbom.py --root . to write it")
                return 1
            if existing != rendered:
                print(f"sbom: {path.name} is out of date; run scripts/sbom.py --root . to regenerate it")
                return 1
        shipped = sum(1 for c in document["components"] if c["scope"] == "required")
        print(f"sbom: OK ({len(document['components'])} components, {shipped} of them shipped)")
        return 0
    for path, rendered in wanted.items():
        path.write_text(rendered, encoding="utf-8")
    print(f"sbom: wrote {args.out} and {args.notices} ({len(document['components'])} components)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
