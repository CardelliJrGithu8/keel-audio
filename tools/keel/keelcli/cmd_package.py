"""keel package: `keel package <bundle name> [--app <exe name>] [--version <v>] [--out <dir>] [--readme <file>]
[--installer [--model <model>] [--license <file>]] [signing options]` zips a product's .clap and .vst3 bundles
from <build>/plugins/<config>/ and its standalone executable from <build>/apps/<config>/ into
<out>/<name>-<version>-<platform>.zip with a manifest.json (files, sizes, SHA-256) inside; the same manifest
is written next to the zip. Debug information and linker by-products are never packaged: the PDBs of the
packaged binaries go into <name>-<version>-<platform>-symbols.zip, in a symbol server's layout. --installer
also builds <out>/<name>-<version>-<platform>-setup.exe, a Windows Setup program whose identity, vendor and
version are the product model's Spec (docs/INSTALLER.md). With a certificate (--pfx, --thumbprint or --dlib)
every binary is signed before it is packaged, and so are the uninstaller and the Setup program
(docs/INSTALLER.md §8)."""
from __future__ import annotations

import json
import os
import platform
import shutil
import struct
import tempfile
import time
import zipfile
from pathlib import Path

from . import signing
from .common import REPO_ROOT, CliError, build_dir, bundle_paths, config_of, run as run_process, sha256_of, tool, write_json, EXE

# The Setup program's choices, in the order it offers them: (title, description, installation root).
COMPONENTS = {
    "vst3": ("VST3 plug-in", "For hosts that load VST3 plug-ins.", "vst3"),
    "clap": ("CLAP plug-in", "For hosts that load CLAP plug-ins.", "clap"),
    "app": ("Standalone application", "Runs without a host, with a Start menu shortcut.", "product"),
}
# Debug information and the linker's by-products, which a build leaves inside and beside bundles: never
# shipped. The PDBs are retained in the symbols archive instead.
BUILD_ONLY_SUFFIXES = {".pdb", ".ilk", ".exp", ".lib"}


def configure(parser, add_common):
    add_common(parser, "Release")
    parser.add_argument("name", help="bundle name (the spec's name, e.g. \"Keel Poly Synth\")")
    parser.add_argument("--app", help="standalone executable name without extension (e.g. keel-poly-synth)")
    parser.add_argument("--version", help="version stamped into the file names and manifest (default: the product Spec's "
                                          "version, or 0.0.0 when no renderer is built); an installer takes only the Spec's")
    parser.add_argument("--out", default=str(REPO_ROOT / "dist"), help="output directory (default: dist/)")
    parser.add_argument("--readme", help="a README or licence file to include")
    parser.add_argument("--installer", action="store_true", help="also build a Windows Setup program (docs/INSTALLER.md)")
    parser.add_argument("--model", help="the model whose Spec is the product's (default: the one whose Spec name is the bundle name)")
    parser.add_argument("--license", help="a UTF-8 text file the Setup program shows for acceptance before it installs anything")
    signing.add_arguments(parser)


def shipped_files(root: Path) -> list[Path]:
    """What a package carries of a file or a bundle: everything but debug information and linker by-products."""
    if root.is_file():
        return [root]
    return [p for p in sorted(root.rglob("*")) if p.is_file() and p.suffix.lower() not in BUILD_ONLY_SUFFIXES]


def arc_name(root: Path, path: Path) -> str:
    return root.name if path == root else f"{root.name}/{path.relative_to(root).as_posix()}"


def add_tree(archive: zipfile.ZipFile, root: Path, manifest: list) -> None:
    for path in shipped_files(root):
        arc = arc_name(root, path)
        archive.write(path, arc)
        manifest.append({"path": arc, "bytes": path.stat().st_size, "sha256": sha256_of(path)})


def codeview_identity(binary: Path) -> tuple[str, str] | None:
    """The PDB file name a binary's CodeView record names and the symbol-server key (GUID and age) that
    matches that PDB to exactly this build; None for a binary linked without debug information."""
    try:
        data = binary.read_bytes()
        if data[:2] != b"MZ":
            return None
        header = struct.unpack_from("<I", data, 0x3C)[0]
        if data[header:header + 4] != b"PE\0\0":
            return None
        sections, = struct.unpack_from("<H", data, header + 6)
        optional_size, = struct.unpack_from("<H", data, header + 20)
        optional = header + 24
        magic, = struct.unpack_from("<H", data, optional)
        directories = optional + (112 if magic == 0x20B else 96)
        if struct.unpack_from("<I", data, directories - 4)[0] <= 6:
            return None
        debug_rva, debug_size = struct.unpack_from("<II", data, directories + 6 * 8)
        start = None
        for index in range(sections):
            entry = optional + optional_size + index * 40
            virtual_size, virtual_address, raw_size, raw_pointer = struct.unpack_from("<IIII", data, entry + 8)
            if virtual_address <= debug_rva < virtual_address + max(virtual_size, raw_size):
                start = debug_rva - virtual_address + raw_pointer
                break
        if start is None:
            return None
        for index in range(debug_size // 28):
            kind, _, _, pointer = struct.unpack_from("<IIII", data, start + index * 28 + 12)
            if kind == 2 and data[pointer:pointer + 4] == b"RSDS":
                first, second, third = struct.unpack_from("<IHH", data, pointer + 4)
                age, = struct.unpack_from("<I", data, pointer + 20)
                path = data[pointer + 24:data.index(b"\0", pointer + 24)].decode("utf-8", errors="replace")
                key = f"{first:08X}{second:04X}{third:04X}{data[pointer + 12:pointer + 20].hex().upper()}{age:X}"
                return path.replace("\\", "/").rsplit("/", 1)[-1], key
    except (OSError, struct.error, ValueError):
        return None
    return None


def symbol_files(items: list) -> list[dict]:
    """The PDB of each packaged binary - the file its CodeView record names, beside the binary - with the key
    that matches it to that binary."""
    found = []
    for _, root in items:
        for binary in signing.portable_executables([root]):
            identity = codeview_identity(binary)
            pdb = binary.parent / (identity[0] if identity else binary.with_suffix(".pdb").name)
            if pdb.is_file():
                found.append({"binary": arc_name(root, binary), "pdb": pdb, "key": identity[1] if identity else None})
    return found


def write_symbols(path: Path, symbols: list, header: dict) -> None:
    """The symbols archive: <pdb>/<key>/<pdb>, the layout a symbol server path (srv*<folder>) reads."""
    manifest = dict(header, symbols=[])
    with zipfile.ZipFile(path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
        for entry in symbols:
            name = entry["pdb"].name
            arc = f"{name}/{entry['key']}/{name}" if entry["key"] else f"unmatched/{entry['binary']}/{name}"
            archive.write(entry["pdb"], arc)
            manifest["symbols"].append({"binary": entry["binary"], "path": arc, "key": entry["key"],
                                        "bytes": entry["pdb"].stat().st_size, "sha256": sha256_of(entry["pdb"])})
        archive.writestr("manifest.json", json.dumps(manifest, indent=2))
    print(f"wrote {path} ({len(symbols)} symbol files, {os.path.getsize(path)} bytes)")


def product_identity(build: Path, config: str, name: str, model: str | None, required: bool) -> dict | None:
    """The product model's Spec as keel-render reports it (id, name, vendor, version, url): the model named
    `model`, or the one whose Spec name is `name`. Without `required`, None when it cannot be found."""
    def unavailable(message: str):
        if required:
            raise CliError(message)
        return None

    renderer = tool(build, config, "tools", "keel-render")
    if not renderer.exists():
        return unavailable(f"keel-render not found at {renderer}: the product's identity comes from its model, so build "
                           f'keel_render_tool first (cmake --build "{build}" --config {config} --target keel_render_tool)')
    if model:
        candidates = [model]
    else:
        listing = run_process([renderer, "--list"], capture=True, check=False)
        candidates = [line.split()[0] for line in listing.stdout.splitlines() if line.strip()]
    matches = []
    for candidate in candidates:
        described = run_process([renderer, "--params", candidate, "--json"], capture=True, check=False)
        try:
            info = json.loads(described.stdout) if described.returncode == 0 else None
        except ValueError:
            info = None
        if info is None:
            if model:
                return unavailable(f"keel-render does not describe the model {model} (keel params list names the models)")
            continue
        if model or info.get("name") == name:
            matches.append(info)
    if len(matches) != 1:
        if matches:
            return unavailable(f"several models' Specs are named {name!r} ({', '.join(m['model'] for m in matches)}): name one with --model")
        return unavailable(f"no model's Spec is named {name!r}: name the product's model with --model")
    identity = matches[0]
    for field in ("id", "name", "vendor", "version"):
        if not identity.get(field):
            return unavailable(f"the Spec of {identity.get('model')} has no {field}, which an installation needs")
    return identity


def build_installer(args, build: Path, config: str, identity: dict, items: list, readme: Path | None, setup: Path,
                    work: Path, sign: bool) -> None:
    pack = tool(build, config, "tools", "keel-pack")
    stub = tool(build, config, "tools", "keel-installer-stub")
    for program in (pack, stub):
        if not program.exists():
            raise CliError(f"{program.name} not found at {program}: build the installer's programs first "
                           f'(cmake --build "{build}" --config {config} --target keel_pack keel_installer_stub)')
    order = list(COMPONENTS)
    components = []
    application = ""
    for kind, root in sorted(items, key=lambda item: order.index(item[0])):
        title, description, destination = COMPONENTS[kind]
        files = [{"source": str(path), "root": destination, "path": arc_name(root, path)} for path in shipped_files(root)]
        components.append({"id": kind, "title": title, "description": description, "default": True, "files": files})
        if kind == "app":
            application = root.name
    if readme is not None:
        components.append({"id": "documents", "title": "Documents", "required": True,
                           "files": [{"source": str(readme.resolve()), "root": "product", "path": readme.name}]})
    url = identity.get("url") or None
    uninstaller = stub
    if sign:
        uninstaller = work / "uninstaller.exe"
        shutil.copy2(stub, uninstaller)
        signing.sign(args, [uninstaller], description=f"Uninstall {identity['name']}", url=url)
    spec = {
        "format": "keel-installer-spec",
        "formatVersion": 1,
        "product": {field: identity.get(field) or "" for field in ("id", "name", "vendor", "version", "url")},
        "license": str(Path(args.license).resolve()) if args.license else "",
        "stub": str(stub.resolve()),
        "uninstaller": str(uninstaller.resolve()),
        "output": str(setup.resolve()),
        "application": application,
        "compress": True,
        "components": components,
    }
    spec_path = work / "installer-spec.json"
    write_json(spec_path, spec)
    packed = run_process([pack, spec_path], capture=True)
    print(packed.stdout.strip())
    if sign:
        signing.sign(args, [setup], description=f"{identity['name']} Setup", url=url)


def run(args):
    build = build_dir(args)
    config = config_of(args, "Release")
    bundles = bundle_paths(build, config, args.name)
    items = []
    for kind in ("clap", "vst3"):
        path = bundles[kind]
        if path.exists():
            items.append((kind, path))
        else:
            print(f"package: no {kind} bundle at {path}")
    if args.app:
        app = build / "apps" / config / (args.app + EXE)
        if app.exists():
            items.append(("app", app))
        else:
            print(f"package: no standalone at {app}")
    readme = None
    if args.readme:
        readme = Path(args.readme)
        if not readme.exists():
            raise CliError(f"readme not found: {readme}")
    if not items:
        raise CliError("nothing to package: build the plugin and app targets first")
    if args.license and not Path(args.license).is_file():
        raise CliError(f"license not found: {args.license}")
    sign = signing.wants_signing(args)
    if (args.installer or sign) and os.name != "nt":
        raise CliError("the Setup program and signing are Windows'; run this on Windows")

    identity = None
    if args.installer or not args.version:
        identity = product_identity(build, config, args.name, args.model, required=args.installer)
    version = args.version or (identity["version"] if identity else "0.0.0")
    if args.installer and version != identity["version"]:
        raise CliError(f"--version {version} is not the version the product reports ({identity['version']}), "
                       "and the installer orders upgrades by the product's own")

    tag = {"Windows": "win", "Darwin": "macos", "Linux": "linux"}.get(platform.system(), platform.system().lower())
    arch = platform.machine().lower().replace("amd64", "x64").replace("x86_64", "x64")
    slug = args.name.lower().replace(" ", "-")
    out_dir = Path(args.out)
    out_dir.mkdir(parents=True, exist_ok=True)
    header = {"name": args.name, "version": version, "platform": f"{tag}-{arch}", "configuration": config,
              "created": time.strftime("%Y-%m-%dT%H:%M:%S")}
    symbols = symbol_files(items)  # from the build's own files: signing a copy changes neither a PDB nor its key
    work = Path(tempfile.mkdtemp(prefix="keel-package-")) if (args.installer or sign) else None
    try:
        if sign:
            # The copies are signed, never the build's own files.
            staged = []
            for kind, path in items:
                target = work / "files" / path.name
                target.parent.mkdir(parents=True, exist_ok=True)
                if path.is_dir():
                    shutil.copytree(path, target, ignore=shutil.ignore_patterns(*(f"*{s}" for s in BUILD_ONLY_SUFFIXES)))
                else:
                    shutil.copy2(path, target)
                staged.append((kind, target))
            items = staged
            product_name = identity["name"] if identity else args.name
            signing.sign(args, signing.portable_executables(path for _, path in items), description=product_name,
                         url=(identity or {}).get("url") or None)

        archive_path = out_dir / f"{slug}-{version}-{tag}-{arch}.zip"
        manifest = dict(header, files=[])
        with zipfile.ZipFile(archive_path, "w", compression=zipfile.ZIP_DEFLATED) as archive:
            for _, path in items:
                add_tree(archive, path, manifest["files"])
            if readme is not None:
                add_tree(archive, readme, manifest["files"])
            archive.writestr("manifest.json", json.dumps(manifest, indent=2))
        write_json(archive_path.with_suffix(".manifest.json"), manifest)
        print(f"wrote {archive_path} ({len(manifest['files'])} files, {os.path.getsize(archive_path)} bytes)")
        if symbols:
            write_symbols(out_dir / f"{slug}-{version}-{tag}-{arch}-symbols.zip", symbols, header)

        if args.installer:
            setup = out_dir / f"{slug}-{version}-{tag}-{arch}-setup.exe"
            build_installer(args, build, config, identity, items, readme, setup, work, sign)
            print(f"wrote {setup} ({os.path.getsize(setup)} bytes)")
    finally:
        if work is not None:
            shutil.rmtree(work, ignore_errors=True)
    return 0
