#!/usr/bin/env python3
"""Audits an installed Keel SDK, and what is built against one (docs/SDK.md).

  sdk_audit.py install --prefix <dir> [--forbid <path>]...
      The installed files. None names a path in the source or build tree - or the prefix itself, since
      an SDK that does cannot be moved. Every #include in an installed header resolves inside the
      SDK. No vendored library's header reaches a public interface, except the two plug-in ABIs, and
      those only from the format adapters' own headers. The package, the helpers, the notices and
      every licence text the notices point at are present.

  sdk_audit.py install-tree --cmake <cmake> --build-dir <dir> --config <config> [--forbid <path>]...
      Installs one configuration of a build tree to a scratch prefix whose path has a space in it, then
      audits that prefix as `install` does. This is keel_check_install, in every build leg.

  sdk_audit.py binaries <file>... [--forbid <path>]... [--report-only]
      Built artifacts - bundles, executables - searched for a forbidden path in ASCII and in UTF-16.

--forbid takes one path and repeats. It took a list once, and a list swallowed the files after it: the
Release audit of the first SDK leg never ran, and reported that as a failure only because argparse did.

Exit codes: 0 clean, 1 findings, 2 the audit could not run.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
import tempfile
from pathlib import Path

TEXT_SUFFIXES = {".cmake", ".hpp", ".h", ".inl", ".in", ".cpp", ".c", ".py", ".md", ".json", ".txt"}
TEXT_NAMES = {"license", "version", "copying"}
# Vendored libraries whose headers must stay behind Keel's own interfaces (docs/DEPENDENCIES.md).
PRIVATE_THIRD_PARTY = re.compile(r"^(ft2build\.h|freetype/|hb\.h|hb-|harfbuzz/|yyjson\.h|stb_image|dr_flac\.h|dr_libs/|catch2/)")
# The plug-in ABIs a bundle's entry point compiles against: allowed, from the adapters' headers only.
FORMAT_ABI = {"clap/": "keel-third-party/clap", "pluginterfaces/": "keel-third-party/vst3"}
INCLUDE = re.compile(r'^[ \t]*#[ \t]*include[ \t]*([<"])([^>"]+)[>"]', re.M)
# Deliberately narrow: only a block consisting entirely of UI includes under this exact feature
# guard may be omitted from a headless package audit. Unknown conditions are still checked.
OPTIONAL_UI_INCLUDES = re.compile(
    r'^[ \t]*#[ \t]*if[ \t]+KEEL_HAS_UI[ \t]*\r?\n'
    r'(?:[ \t]*#[ \t]*include[ \t]*[<"]keel/ui/[^>"]+[>"][ \t]*\r?\n)+'
    r'[ \t]*#[ \t]*endif[ \t]*(?:\r?\n|$)', re.M)
# A header that does not compile alone declares what includes it (cmake/keel_module.cmake).
FRAGMENT = re.compile(r"^// keel:fragment (<([^>]+)>|keel_add_simd_kernels)[ \t]*$", re.M)
REQUIRED = [
    "share/keel/docs/GETTING_STARTED.md",
    "share/keel/tools/keel/templates/preview.py.in",
    "share/keel/tools/keel/templates/scenario_effect.json.in",
    "share/keel/tools/keel/templates/scenario_instrument.json.in",
    "share/keel/tools/keel/keelcli/validation_report.py",
    "share/keel/tools/keel/keelcli/validation-report.schema.json",
    "lib/cmake/Keel/KeelConfig.cmake",
    "lib/cmake/Keel/KeelConfigVersion.cmake",
    "lib/cmake/Keel/KeelTargets.cmake",
    "lib/cmake/Keel/keel_options.cmake",
    "lib/cmake/Keel/keel_targets.cmake",
    "lib/cmake/Keel/keel_simd.cmake",
    "lib/cmake/Keel/keel_resources.cmake",
    "lib/cmake/Keel/keel_render_models.cmake",
    "lib/cmake/Keel/keel_installer.cmake",
    "lib/cmake/Keel/keel_clap_plugin.cmake",
    "lib/cmake/Keel/keel_vst3_plugin.cmake",
    "lib/cmake/Keel/keel_app.cmake",
    "lib/cmake/Keel/templates/clap_entry.cpp.in",
    "lib/cmake/Keel/templates/vst3_entry.cpp.in",
    "lib/cmake/Keel/templates/app_main.cpp.in",
    "share/keel/LICENSE",
    "share/keel/NOTICES.md",
    "share/keel/sbom.cdx.json",
    "share/keel/VERSION",
    "share/keel/src/guard_new.cpp",
    "share/keel/src/test_main.cpp",
    "share/keel/src/bench_main.cpp",
    "share/keel/tools/keel/keel.py",
    "share/keel/tools/keel/keelcli/cmd_embed.py",
    "share/keel/tools/keel/keelcli/cmd_new.py",
    "share/keel/tools/render/main.cpp",
    "share/keel/tools/render/report.cpp",
    "share/keel/tools/render/report.hpp",
    "share/keel/tools/vst3/module_info.cpp",
    "share/keel/tools/installer/text.cpp",
    "share/keel/tools/installer/text.hpp",
    "share/keel/tools/installer/payload.cpp",
    "share/keel/tools/installer/payload.hpp",
    "share/keel/tools/installer/codec.cpp",
    "share/keel/tools/installer/codec.hpp",
    "share/keel/tools/installer/registry.cpp",
    "share/keel/tools/installer/registry.hpp",
    "share/keel/tools/installer/record.cpp",
    "share/keel/tools/installer/record.hpp",
    "share/keel/tools/installer/engine.cpp",
    "share/keel/tools/installer/engine.hpp",
    "share/keel/tools/installer/wizard.cpp",
    "share/keel/tools/installer/wizard.hpp",
    "share/keel/tools/installer/pack.cpp",
    "share/keel/tools/installer/pack.hpp",
    "share/keel/tools/installer/stub_main.cpp",
    "share/keel/tools/installer/pack_main.cpp",
    "share/keel/tools/installer/installer.manifest",
    "share/keel/tools/keel/keelcli/cmd_package.py",
    "share/keel/tools/keel/keelcli/cmd_sign.py",
    "share/keel/tools/keel/keelcli/signing.py",
    "share/keel/scripts/validate_clap.py",
    "share/keel/scripts/validate_vst3.py",
]


def variants(path: str) -> list[str]:
    """The spellings a path takes in a file: either separator, and C-escaped backslashes. Lower case,
    because Windows paths compare without it and a tool may have changed it."""
    raw = path.rstrip("/\\")
    forward = raw.replace("\\", "/")
    back = raw.replace("/", "\\")
    spellings = {forward.lower(), back.lower(), back.replace("\\", "\\\\").lower()}
    return sorted(s for s in spellings if len(s) > 3)


def is_text(path: Path) -> bool:
    return path.suffix.lower() in TEXT_SUFFIXES or path.name.lower() in TEXT_NAMES


def header_includes(text: str, ui_disabled: bool) -> list[tuple[str, str]]:
    if ui_disabled:
        text = OPTIONAL_UI_INCLUDES.sub("", text)
    return INCLUDE.findall(text)


def version_records(prefix: Path) -> tuple[dict[str, str], list[str]]:
    """What an installed prefix says about which Keel it is, and where it contradicts itself.

    Keel's version has a single source, keel/base/platform.hpp, and the build derives the CMake package
    version and share/keel/VERSION from it (docs/SDK.md, Compatibility). A prefix whose three records
    disagree is a prefix two installs wrote over each other - the mix of releases a product must never
    build against, where the headers describe libraries they do not match. All three files are in
    REQUIRED_FILES, so a real audit always has three records to compare; the guards here only keep the
    version check from being the thing that reports an already-reported missing file.
    """
    records: dict[str, str] = {}
    problems: list[str] = []

    version_file = prefix / "share/keel/VERSION"
    if version_file.is_file():
        records["share/keel/VERSION"] = version_file.read_text(encoding="utf-8").strip()

    platform_header = prefix / "include/keel/base/platform.hpp"
    if platform_header.is_file():
        text = platform_header.read_text(encoding="utf-8")
        found = [re.findall(rf"^#define[ \t]+KEEL_VERSION_{part}[ \t]+([0-9]+)[ \t]*$", text, re.M)
                 for part in ("MAJOR", "MINOR", "PATCH")]
        if all(len(matches) == 1 for matches in found):
            records["the KEEL_VERSION_* macros"] = ".".join(matches[0] for matches in found)
        else:
            problems.append("include/keel/base/platform.hpp does not define KEEL_VERSION_MAJOR, MINOR and PATCH "
                            "exactly once each, so the installed headers do not say which Keel they are")

    package_file = prefix / "lib/cmake/Keel/KeelConfigVersion.cmake"
    if package_file.is_file():
        match = re.search(r'^set\(PACKAGE_VERSION\s+"([^"]+)"\)', package_file.read_text(encoding="utf-8"), re.M)
        if match:
            records["the CMake package"] = match.group(1)

    if len(set(records.values())) > 1:
        disagreement = ", ".join(f"{name} says {value}" for name, value in sorted(records.items()))
        problems.append(f"the installed SDK does not agree with itself about its version ({disagreement}); "
                        "a prefix two releases wrote into cannot be built against")
    return records, problems


def audit_install(prefix: Path, forbid: list[str], configuration: str | None = None) -> int:
    problems: list[str] = []
    if not prefix.is_dir():
        print(f"sdk_audit: no installed SDK at {prefix}")
        return 2

    # ---- the package is all there ----------------------------------------------------------------
    for relative in REQUIRED:
        if not (prefix / relative).is_file():
            problems.append(f"missing {relative}")
    per_config = sorted(p.name for p in (prefix / "lib/cmake/Keel").glob("KeelTargets-*.cmake"))
    if not per_config:
        problems.append("no configuration is installed (no lib/cmake/Keel/KeelTargets-<config>.cmake)")
    if configuration and not (prefix / "lib" / configuration).is_dir():
        problems.append(f"lib/{configuration}/ is missing although that configuration was installed")

    # ---- nothing names a machine path ----------------------------------------------------------------
    # The prefix itself too: CMake writes the exported targets relative to their own location, and a
    # file that spelled the prefix out would break the moment the SDK is copied somewhere else.
    needles = {spelling: origin for origin in [*forbid, str(prefix)] for spelling in variants(origin)}
    scanned = 0
    for path in sorted(prefix.rglob("*")):
        if not path.is_file() or not is_text(path):
            continue
        data = path.read_bytes()
        if b"\x00" in data:
            continue
        scanned += 1
        text = data.decode("utf-8", errors="replace").lower()
        for spelling, origin in needles.items():
            if spelling in text:
                problems.append(f"{path.relative_to(prefix).as_posix()} names {origin}")
                break

    # ---- every include resolves inside the SDK, and nothing private leaks ----------------------------
    include_root = prefix / "include"
    config = prefix / "lib/cmake/Keel/KeelConfig.cmake"
    # The package records this feature explicitly. Missing UI headers alone are never permission
    # to skip them: a damaged UI-enabled installation must still fail the audit.
    ui_disabled = config.is_file() and re.search(r"^set\(KEEL_BUILD_UI OFF\)\s*$",
                                               config.read_text(encoding="utf-8"), re.M) is not None
    headers = 0
    for header in sorted(include_root.rglob("*")):
        if not header.is_file() or header.suffix not in (".hpp", ".h", ".inl"):
            continue
        relative = header.relative_to(include_root).as_posix()
        if relative.startswith("keel-third-party/"):
            continue  # the vendored ABIs include each other; they are installed whole
        headers += 1
        for kind, target in header_includes(header.read_text(encoding="utf-8", errors="replace"), ui_disabled):
            if PRIVATE_THIRD_PARTY.match(target):
                problems.append(f"{relative} includes <{target}>, a vendored header that must stay behind Keel's interfaces")
                continue
            abi = next((root for start, root in FORMAT_ABI.items() if target.startswith(start)), None)
            if abi is not None:
                if not relative.startswith("keel/formats/"):
                    problems.append(f"{relative} includes the plug-in ABI <{target}> outside the format adapters")
                elif not (include_root / abi / target).is_file():
                    problems.append(f"{relative} includes <{target}>, which the SDK does not install")
                continue
            if target.startswith("..") or "/src/" in f"/{target}":
                problems.append(f"{relative} includes {target}, which reaches outside the public headers")
                continue
            if target.startswith("keel/"):
                if not (include_root / target).is_file():
                    problems.append(f"{relative} includes <{target}>, which the SDK does not install")
            elif kind == '"' and not ((header.parent / target).is_file() or (include_root / target).is_file()):
                problems.append(f'{relative} includes "{target}", which the SDK does not install')

    # ---- a header that says it is a fragment is one --------------------------------------------------
    # A fragment is excluded from the header-by-header compile, so its claim is checked here instead of
    # trusted: a fragment of a header is included by that header and by no other installed header, and
    # a kernel fragment by no installed header at all.
    included_by: dict[str, set[str]] = {}
    fragments: dict[str, str | None] = {}
    for header in sorted(include_root.rglob("*.hpp")):
        relative = header.relative_to(include_root).as_posix()
        if relative.startswith("keel-third-party/"):
            continue
        text = header.read_text(encoding="utf-8", errors="replace")
        marker = FRAGMENT.search(text[:2048])
        if marker:
            fragments[relative] = marker.group(2)
        for _kind, target in INCLUDE.findall(text):
            included_by.setdefault(target, set()).add(relative)
    for fragment, parent in sorted(fragments.items()):
        includers = included_by.get(fragment, set()) - {fragment}
        if parent is None:
            if includers:
                problems.append(f"{fragment} says only SIMD kernel units include it, but {', '.join(sorted(includers))} does")
        elif not (include_root / parent).is_file():
            problems.append(f"{fragment} says it is a fragment of <{parent}>, which the SDK does not install")
        elif includers != {parent}:
            problems.append(f"{fragment} says <{parent}> alone includes it, but it is included by {', '.join(sorted(includers)) or 'nothing'}")

    # ---- the notices are true in the SDK as well as in the tree ----------------------------------------
    notices = prefix / "share/keel/NOTICES.md"
    licence_texts = 0
    if notices.is_file():
        for match in re.finditer(r"Licence text: `([^`]+)`", notices.read_text(encoding="utf-8")):
            licence_texts += 1
            if not (prefix / "share/keel" / match.group(1)).is_file():
                problems.append(f"NOTICES.md points at {match.group(1)}, which the SDK does not install")

    # ---- one release, not two -------------------------------------------------------------------------
    versions, version_problems = version_records(prefix)
    problems.extend(version_problems)

    if problems:
        print(f"sdk_audit: {len(problems)} problem(s) in {prefix}:")
        for problem in problems:
            print(f"  {problem}")
        return 1
    agreed = next(iter(set(versions.values())), "unknown")
    print(f"sdk_audit: OK (Keel {agreed} agreed by {len(versions)} of its own records; "
          f"{scanned} text files, {headers} public headers of which {len(fragments)} fragments, {licence_texts} licence texts; "
          f"configurations: {', '.join(n[len('KeelTargets-'):-len('.cmake')] for n in per_config)})")
    return 0


def audit_install_tree(cmake: str, build_dir: str, configuration: str, forbid: list[str]) -> int:
    with tempfile.TemporaryDirectory(prefix="keel-sdk-audit-") as scratch:
        prefix = Path(scratch) / "Keel SDK"
        result = subprocess.run(
            [cmake, "--install", build_dir, "--config", configuration, "--prefix", str(prefix)],
            capture_output=True, text=True, check=False,
        )
        if result.returncode != 0:
            print(result.stdout[-4000:])
            print(result.stderr[-4000:])
            print(f"sdk_audit: cmake --install failed ({result.returncode})")
            return 2
        return audit_install(prefix, forbid, configuration)


def audit_binaries(files: list[str], forbid: list[str], report_only: bool) -> int:
    findings = 0
    for name in files:
        path = Path(name)
        if not path.is_file():
            print(f"sdk_audit: no such file {path}")
            return 2
        data = path.read_bytes().lower()
        for origin in forbid:
            for spelling in variants(origin):
                for encoding, needle in (("ASCII", spelling.encode("utf-8")), ("UTF-16", spelling.encode("utf-16-le"))):
                    count = data.count(needle)
                    if count:
                        findings += 1
                        print(f"  {path.name}: {count} {encoding} occurrence(s) of {origin}")
    if findings:
        verdict = "reported" if report_only else "found"
        print(f"sdk_audit: {findings} embedded path finding(s) {verdict} in {len(files)} file(s)")
        return 0 if report_only else 1
    print(f"sdk_audit: OK ({len(files)} file(s) name no forbidden path)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    install = commands.add_parser("install")
    install.add_argument("--prefix", required=True)
    install.add_argument("--forbid", action="append", default=[])
    tree = commands.add_parser("install-tree")
    tree.add_argument("--cmake", required=True)
    tree.add_argument("--build-dir", required=True)
    tree.add_argument("--config", required=True)
    tree.add_argument("--forbid", action="append", default=[])
    binaries = commands.add_parser("binaries")
    binaries.add_argument("--forbid", action="append", default=[])
    binaries.add_argument("--report-only", action="store_true")
    binaries.add_argument("files", nargs="+")
    args = parser.parse_args()
    if args.command == "install":
        return audit_install(Path(args.prefix), args.forbid)
    if args.command == "install-tree":
        return audit_install_tree(args.cmake, args.build_dir, args.config, args.forbid)
    return audit_binaries(args.files, args.forbid, args.report_only)


if __name__ == "__main__":
    sys.exit(main())
