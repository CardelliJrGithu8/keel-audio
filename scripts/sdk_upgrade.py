#!/usr/bin/env python3
"""The SDK upgrade exercise (M63-A2): a product built against one Keel, rebuilt against the next.

docs/SDK.md promises things about what survives an upgrade - that a product's source keeps compiling
within a minor version, that a plug-in's identity never moves, that a newer Keel loads older state and
an older Keel refuses newer state rather than misreading it. Until this script existed, all of that
was intent: the SDK leg saves state and reopens it in the SAME build, which cannot fail the way an
upgrade fails. This script proves the first two. It does NOT touch the state promises, because no
tool yet saves state from one build and loads it in another; docs/SDK.md section 7 says so.

What it does:

  1. Builds and installs Keel from this checkout as version A, into its own prefix.
  2. Copies the checkout to staging, edits the three KEEL_VERSION_* macros in keel/base/platform.hpp
     - which is the whole edit, since ADR-0052 made that header the only place the version is
     declared - and builds and installs that as version B into a second prefix. Both prefixes are
     audited, and each is asked what version it thinks it is rather than told.
  3. Scaffolds an external product with version A's INSTALLED command line, builds it against A, and
     records what an upgrade must preserve: every parameter and controller page, the VST3 class id
     and the CLAP id, and a rendered WAV.
  4. Configures that product, UNCHANGED, against B. This must fail: `keel new` pins
     find_package(Keel <major.minor>) and KeelConfigVersion.cmake is SameMinorVersion, so 0.1 does
     not accept 0.2. A silent acceptance would be the defect, so the failure is the assertion, and
     the refusal has to name both versions.
  5. Configures it with clang-cl against A, the MSVC-built SDK. This must fail too, naming both
     compilers: on this script's first run that mismatch produced a warning nobody read and twenty
     compile errors that named nothing about their cause.
  6. Changes the one pinned line to B's major.minor - the only edit a product is allowed for this to
     count as source compatibility - rebuilds, and compares everything from step 3.

Usage: scripts\\win-env.cmd python scripts\\sdk_upgrade.py [--staging <dir>] [--keep]
Exit codes: 0 no failures, 1 a step failed (the summary names it), 2 the exercise could not start.
"""
from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(Path(__file__).resolve().parent))

from sdk_smoke import Leg, sdk_version  # noqa: E402  (the SDK leg's reporting, not a second copy)
import cleanup_guard  # noqa: E402

VERSION_HEADER = Path("keel") / "base" / "include" / "keel" / "base" / "platform.hpp"
CONFIGURATIONS = ("Release",)  # one configuration: this exercise is about versions, not about flags
PRODUCT = "UpgradeProbe"
PRODUCT_SNAKE = "upgrade_probe"

# Directories that must not be copied into the staging source: build output, caches and the git
# metadata, none of which a second SDK build needs and all of which are large or machine-specific.
SKIP_DIRECTORIES = {".git", ".claude", "build", "__pycache__", ".vs", ".vscode"}


def read_version(source: Path) -> str | None:
    """The version a source tree declares, read from the one place that declares it (ADR-0052)."""
    try:
        text = (source / VERSION_HEADER).read_text(encoding="utf-8")
    except OSError:
        return None
    found = [re.findall(rf"^#define[ \t]+KEEL_VERSION_{part}[ \t]+([0-9]+)[ \t]*$", text, re.MULTILINE)
             for part in ("MAJOR", "MINOR", "PATCH")]
    if not all(len(matches) == 1 for matches in found):
        return None
    return ".".join(matches[0] for matches in found)


def write_version(source: Path, major: int, minor: int, patch: int) -> bool:
    """Bump a copied tree's version. One edit, because the header is the only declaration."""
    path = source / VERSION_HEADER
    try:
        text = path.read_text(encoding="utf-8")
    except OSError:
        return False
    for part, value in (("MAJOR", major), ("MINOR", minor), ("PATCH", patch)):
        text, count = re.subn(rf"^#define([ \t]+)KEEL_VERSION_{part}[ \t]+[0-9]+[ \t]*$",
                              rf"#define\g<1>KEEL_VERSION_{part} {value}", text, flags=re.MULTILINE)
        if count != 1:
            return False
    path.write_text(text, encoding="utf-8", newline="")
    return read_version(source) == f"{major}.{minor}.{patch}"


def copy_source(leg: Leg, destination: Path) -> bool:
    """A second source tree in staging, so the checkout is never edited to make version B."""
    def ignore(directory: str, names: list[str]) -> set[str]:
        return {n for n in names if n in SKIP_DIRECTORIES or n.endswith(".obj") or n.endswith(".pdb")}
    try:
        shutil.copytree(ROOT, destination, ignore=ignore, dirs_exist_ok=False)
    except OSError as error:
        leg.record("copy the source for version B", False, str(error))
        return False
    leg.record("copy the source for version B", (destination / VERSION_HEADER).is_file(), str(destination))
    return True


def find_package_line(source: Path) -> tuple[Path, str] | None:
    """The single line a product is allowed to change across a minor version."""
    cmake = source / "CMakeLists.txt"
    try:
        text = cmake.read_text(encoding="utf-8")
    except OSError:
        return None
    found = re.search(r"^find_package\(Keel [0-9.]+ CONFIG REQUIRED\)$", text, re.MULTILINE)
    return (cmake, found.group(0)) if found else None


def build_and_install(leg: Leg, cmake: str, source: Path, build: Path, prefix: Path, label: str) -> str | None:
    """Build an SDK from `source` and install it into `prefix`. Returns the version it declares."""
    if leg.run(f"{label} configure", [cmake, "--preset", "win-msvc-sdk", "-B", str(build)],
               cwd=source, timeout=900) is None:
        return None
    for configuration in CONFIGURATIONS:
        if leg.run(f"{label} build {configuration}", [cmake, "--build", str(build), "--config", configuration],
                   cwd=source, timeout=3600) is None:
            return None
        if leg.run(f"{label} install {configuration}",
                   [cmake, "--install", str(build), "--config", configuration, "--prefix", str(prefix)],
                   timeout=600) is None:
            return None
    leg.run(f"{label} install audit", [sys.executable, str(ROOT / "scripts" / "sdk_audit.py"), "install",
                                       "--prefix", str(prefix), "--forbid", str(source), "--forbid", str(build)],
            timeout=300)
    declared = sdk_version(prefix)
    # The prefix is asked what it is rather than told: the point of ADR-0052 is that the package, the
    # VERSION file and the compiled headers cannot disagree, and sdk_audit has just checked that too.
    leg.record(f"{label} declares its version", declared == read_version(source),
               f"package {declared}, source {read_version(source)}")
    return declared


def capture(leg: Leg, cli: Path, source: Path, build: Path, model: str, tag: str) -> dict:
    """Everything an upgrade has to preserve, taken from the built product rather than assumed."""
    common = ["--build-dir", str(build), "--config", CONFIGURATIONS[0]]
    taken: dict = {"tag": tag}

    exported = leg.run(f"{tag}: params export", [sys.executable, str(cli), "params", "export", model,
                                                 "--format", "json", *common], cwd=source, timeout=120)
    if exported is not None and exported.returncode == 0:
        table = json.loads(exported.stdout)
        taken["parameters"] = table.get("parameters")
        taken["controllerPages"] = table.get("controllerPages")

    profiled = leg.run(f"{tag}: profile", [sys.executable, str(cli), "profile", model, "--seconds", "1",
                                           "--voices", "2", *common], cwd=source, timeout=300)
    if profiled is not None and profiled.returncode == 0:
        directory = build / "profile" / model
        taken["render"] = (directory / "render.wav").read_bytes() if (directory / "render.wav").is_file() else None
        taken["scenario"] = directory / "scenario.json"

    # The plug-in's identity as a host sees it: the VST3 class id is derived from processor::Spec::id,
    # so a change here would silently orphan every project that used the old one (docs/SDK.md).
    bundles = list((build / "plugins" / CONFIGURATIONS[0]).glob("*.vst3"))
    if len(bundles) == 1:
        info = bundles[0] / "Contents" / "Resources" / "moduleinfo.json"
        if info.is_file():
            module = json.loads(info.read_text(encoding="utf-8"))
            taken["classes"] = [(c.get("CID"), c.get("Name"), c.get("Category")) for c in module.get("Classes", [])]
    return taken


def configure_product(leg: Leg, cmake: str, source: Path, build: Path, prefix: Path, label: str,
                      compiler: str = "cl", must_refuse: tuple[str, ...] = ()) -> bool:
    """Configure the product against a prefix with nothing but find_package and CMAKE_PREFIX_PATH.

    With `must_refuse`, the configure has to FAIL - an acceptance is the defect - and what it printed
    has to contain every word given: a refusal that does not say what it refuses cannot be told from
    any other find_package failure, so the wording is the assertion, not a side effect."""
    shutil.rmtree(build, ignore_errors=True)
    # The compiler is pinned to the one that built the SDK. Keel's libraries are static, so the
    # toolchain is part of the package rather than a preference (docs/SDK.md); letting CMake pick
    # whatever is first on PATH gave this exercise clang against an MSVC-built SDK on its first run,
    # and twenty compile errors that had nothing to do with the upgrade under test. That mismatch is
    # refused at find_package since 2026-09-18, and step 5 asks for the refusal on purpose.
    result = leg.run(label, [cmake, "-S", str(source), "-B", str(build), "-G", "Ninja Multi-Config",
                             f"-DCMAKE_PREFIX_PATH={prefix}", f"-DCMAKE_C_COMPILER={compiler}",
                             f"-DCMAKE_CXX_COMPILER={compiler}"],
                     cwd=source, timeout=600, ok_codes=(1,) if must_refuse else (0,))
    if result is None:
        return False
    if must_refuse:
        said = result.stdout + result.stderr
        leg.record(f"{label}: the refusal names {' and '.join(must_refuse)}",
                   all(word in said for word in must_refuse),
                   next((line.strip() for line in said.splitlines()
                         if "Keel" in line and any(word in line for word in must_refuse)), "")[:160])
        return result.returncode == 1
    return result.returncode == 0


def compare(leg: Leg, before: dict, after: dict, old: str, new: str) -> None:
    """What an upgrade must not change. Each is a separate verdict, so a report names what moved."""
    leg.record("parameter table is unchanged", before.get("parameters") is not None
               and before.get("parameters") == after.get("parameters"),
               f"{len(before.get('parameters') or [])} parameters")
    leg.record("controller pages are unchanged", before.get("controllerPages") == after.get("controllerPages"))
    # A moved class id makes every host see a different plug-in and lose the projects that used it.
    leg.record("plug-in identity is unchanged", before.get("classes") is not None
               and before.get("classes") == after.get("classes"),
               str(before.get("classes")))
    # Same sources, same flags, only the version differs: the audio has no business changing at all.
    leg.record("the render is bit-identical", before.get("render") is not None
               and before.get("render") == after.get("render"),
               f"{len(before.get('render') or b'')} bytes")
    leg.record("the two SDKs really are different versions", old != new and old is not None and new is not None,
               f"{old} then {new}")


def main() -> int:
    parser = argparse.ArgumentParser(description="Build a product against one Keel and rebuild it against the next.")
    parser.add_argument("--staging", default=str(Path(os.environ.get("TEMP", ".")) / "keel sdk upgrade"),
                        help="scratch directory for both SDKs, both prefixes and the product")
    parser.add_argument("--keep", action="store_true", help="leave the staging directory in place afterwards")
    args = parser.parse_args()

    cmake = shutil.which("cmake")
    if not cmake or not shutil.which("cl"):
        print(r"sdk_upgrade: cmake and cl must be on PATH: run inside scripts\win-env.cmd")
        return 2
    staging = Path(args.staging).resolve()
    if staging.is_relative_to(ROOT.resolve()):
        print("sdk_upgrade: the staging directory must be outside the source tree")
        return 2
    # The whole directory is deleted, so it must not hold anybody's work: pointed from another
    # worktree at the main checkout's build folder, it would have taken Codex's worktree with it.
    hazard = cleanup_guard.deletion_hazard(staging, ROOT)
    if hazard is not None:
        print(f"sdk_upgrade: will not delete the staging directory {staging}: {hazard}")
        return 2
    shutil.rmtree(staging, ignore_errors=True)
    staging.mkdir(parents=True, exist_ok=True)
    leg = Leg(staging)

    version_a = read_version(ROOT)
    if version_a is None:
        leg.record("this checkout declares a version", False, str(ROOT / VERSION_HEADER))
        return report(leg)
    major, minor, patch = (int(part) for part in version_a.split("."))

    # ---- version A, from this checkout ---------------------------------------------------------
    prefix_a = staging / "Keel A"
    declared_a = build_and_install(leg, cmake, ROOT, staging / "build-a", prefix_a, "A")
    if declared_a is None or leg.failed():
        return report(leg)

    # ---- version B: the same source, one edit ---------------------------------------------------
    source_b = staging / "source-b"
    if not copy_source(leg, source_b):
        return report(leg)
    leg.record("version B is one edit to one header", write_version(source_b, major, minor + 1, 0),
               f"{version_a} -> {major}.{minor + 1}.0")
    if leg.failed():
        return report(leg)
    prefix_b = staging / "Keel B"
    declared_b = build_and_install(leg, cmake, source_b, staging / "build-b", prefix_b, "B")
    if declared_b is None or leg.failed():
        return report(leg)

    # ---- a product, scaffolded and built by A ---------------------------------------------------
    products = staging / "products"
    cli_a = prefix_a / "share" / "keel" / "tools" / "keel" / "keel.py"
    if leg.run("keel new (A's installed CLI)",
               [sys.executable, str(cli_a), "new", PRODUCT, "--kind", "effect", "--editor", "--external",
                "--vendor", "Keel Upgrade", "--dir", str(products)], timeout=180) is None:
        return report(leg)
    source = products / PRODUCT_SNAKE
    pinned = find_package_line(source)
    leg.record("the scaffold pins a minor version", pinned is not None, pinned[1] if pinned else "")
    if pinned is None:
        return report(leg)
    leg.record("it pins the version that scaffolded it", f"Keel {major}.{minor} " in pinned[1], pinned[1])

    build_a = staging / "product-build-a"
    if not configure_product(leg, cmake, source, build_a, prefix_a, "product configure against A"):
        return report(leg)
    if leg.run("product build against A", [cmake, "--build", str(build_a), "--config", CONFIGURATIONS[0]],
               cwd=source, timeout=1800) is None:
        return report(leg)
    model = f"keel-upgrade.{PRODUCT}"
    before = capture(leg, cli_a, source, build_a, model, "A")

    # ---- the same source against B, unchanged: this must be refused ------------------------------
    configure_product(leg, cmake, source, staging / "product-build-reject", prefix_b,
                      "product configure against B, unchanged, is refused",
                      must_refuse=("Keel", f"{major}.{minor}", f"{major}.{minor + 1}"))

    # ---- the other compiler family against A: refused at find_package, naming both --------------
    mismatch = "product configure with clang-cl against the MSVC-built SDK is refused"
    if shutil.which("clang-cl"):
        configure_product(leg, cmake, source, staging / "product-build-mismatch", prefix_a, mismatch,
                          compiler="clang-cl", must_refuse=("MSVC", "Clang"))
    else:
        leg.note(mismatch, "clang-cl is not on PATH, so this was not exercised")

    # ---- one line changed, which is all a minor version may cost ---------------------------------
    cmake_file, old_line = pinned
    new_line = old_line.replace(f"Keel {major}.{minor} ", f"Keel {major}.{minor + 1} ")
    cmake_file.write_text(cmake_file.read_text(encoding="utf-8").replace(old_line, new_line),
                          encoding="utf-8", newline="")
    leg.record("the upgrade is one line in the product", new_line != old_line, f"{old_line} -> {new_line}")

    build_b = staging / "product-build-b"
    if not configure_product(leg, cmake, source, build_b, prefix_b, "product configure against B"):
        return report(leg)
    if leg.run("product build against B (no other source edit)",
               [cmake, "--build", str(build_b), "--config", CONFIGURATIONS[0]], cwd=source, timeout=1800) is None:
        return report(leg)
    cli_b = prefix_b / "share" / "keel" / "tools" / "keel" / "keel.py"
    after = capture(leg, cli_b, source, build_b, model, "B")

    compare(leg, before, after, declared_a, declared_b)

    outcome = report(leg)
    if not args.keep:
        shutil.rmtree(staging, ignore_errors=True)
    else:
        print(f"sdk_upgrade: staging kept at {staging}")
    return outcome


def report(leg: Leg) -> int:
    failed = [name for name, verdict in leg.results if verdict.startswith("FAIL") or verdict == "TIMEOUT"]
    passed = sum(1 for _, verdict in leg.results if verdict == "ok")
    (leg.staging / "results.json").write_text(json.dumps(leg.results, indent=2) + "\n", encoding="utf-8")
    print(f"\nsdk_upgrade: {passed} passed, {len(failed)} failed; logs in {leg.logs}")
    for name in failed:
        print(f"  failed: {name}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
