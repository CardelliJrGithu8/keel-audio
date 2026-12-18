#!/usr/bin/env python3
"""The SDK leg (docs/SDK.md, docs/TESTING.md): proves that Keel installs as an SDK and that products
build against that SDK from outside the source tree.

  1. Configures the win-msvc-sdk preset - no tests, benchmarks, examples, tools or products - builds
     Release and Guarded, and compiles every public header on its own (CMake's header-set
     verification).
  2. Installs both configurations into a staging prefix outside the source tree, whose path has a
     space in it, and audits it (scripts/sdk_audit.py install).
  3. Scaffolds an effect and an instrument, each with an editor, with the keel command line that the
     SDK INSTALLED (`keel new --external`), so the templates and the CLI are proven from the SDK.
  4. Configures each product with nothing but find_package(Keel) and the prefix on CMAKE_PREFIX_PATH,
     builds Guarded and Release, and runs its tests and installed CLI renderer checks in both.
     Also builds a renderer with no product registrations, from a subdirectory, with single-config Ninja.
  5. Checks what came out: the .clap, the .vst3 and the app exist; the Release artifacts name no path
     in the source tree, the SDK's build tree or the prefix; the Guarded artifacts are reported the
     same way; the standalone app answers --help; and the VST3 SDK validator and clap-validator run on
     the Release bundles where they are installed (scripts/validate_*.py say how to get them).
     Runs each product's generated preview.py walkthrough, checks audible automated renders and
     state reopening without automation, verifies complete local Release packages, and builds each
     product's Windows Setup program with the installed CLI, installs it under a test root and uninstalls it.
  6. With --examples, also builds the example consumers - rate conversion, the stream and pitched
     samplers and the curve shaper - against the installed SDK and checks their output against
     independent references. Without it the leg is the SDK contract alone, so an experimental
     example cannot fail it.

Usage: scripts\\win-env.cmd python scripts\\sdk_smoke.py [--staging <dir>] [--sdk-build-dir <dir>] [--skip-sdk-build]
       [--examples] [--require-validators]
Exit codes: 0 no failures (an unavailable external validator is reported as skipped, or fails with
--require-validators), 1 a step failed (the summary names it, and results.json beside the logs keeps
every verdict), 2 the leg could not start.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import struct
import sys
import tempfile
import time
import zipfile
from pathlib import Path

import cleanup_guard  # this script's own directory is on the path when it runs

ROOT = Path(__file__).resolve().parents[1]
PRODUCTS = [
    # (class name, kind, display name, app name)
    ("SmokeEffect", "effect", "Smoke Effect", "smoke-effect"),
    ("SmokeSynth", "instrument", "Smoke Synth", "smoke-synth"),
]
CONFIGURATIONS = ["Guarded", "Release"]
# A validator configured through the environment is not part of the checkout, so it stays configured.
VALIDATOR_VARIABLES = ("KEEL_CLAP_VALIDATOR", "KEEL_VST3_VALIDATOR")


class Leg:
    def __init__(self, staging: Path):
        self.staging = staging
        self.logs = staging / "logs"
        self.logs.mkdir(parents=True, exist_ok=True)
        self.results: list[tuple[str, str]] = []
        # Nothing of the source checkout may reach the products' builds but what the SDK installed.
        self.env = {k: v for k, v in os.environ.items()
                    if not k.upper().startswith("KEEL_") or k.upper() in VALIDATOR_VARIABLES}
        self.sdk_version: str | None = None

    def run(self, name: str, command: list[str], cwd: Path | None = None, timeout: int = 1800,
            required: bool = True, ok_codes: tuple[int, ...] = (0,),
            skip_codes: tuple[int, ...] = (), informational: bool = False) -> subprocess.CompletedProcess | None:
        log = self.logs / f"{len(self.results):02d}-{name}.log"
        started = time.monotonic()
        try:
            result = subprocess.run(command, cwd=cwd, env=self.env, capture_output=True, text=True,
                                    timeout=timeout, check=False, errors="replace")
        except subprocess.TimeoutExpired:
            log.write_text(f"$ {' '.join(command)}\ntimed out after {timeout} s\n", encoding="utf-8")
            self.results.append((name, "TIMEOUT"))
            print(f"[TIMEOUT] {name} ({timeout} s) - {log}")
            return None
        except OSError as error:
            # An executable a step expected and did not find is that step's failure, not the leg's end.
            log.write_text(f"$ {' '.join(command)}\ncould not start: {error}\n", encoding="utf-8")
            self.results.append((name, "FAIL (not started)"))
            print(f"[ FAIL ] {name} could not start: {error} - {log}")
            return None
        log.write_text(f"$ {' '.join(command)}\nexit code {result.returncode}\n\n{result.stdout}\n{result.stderr}",
                       encoding="utf-8")
        seconds = time.monotonic() - started
        if result.returncode in skip_codes:
            self.results.append((name, "skip"))
            print(f"[ skip ] {name} (external validator unavailable; see {log})")
        elif result.returncode in ok_codes:
            self.results.append((name, "info" if informational else "ok"))
            print(f"[{' info ' if informational else '  ok  '}] {name} ({seconds:.0f} s)")
        else:
            verdict = "FAIL" if required else "note"
            self.results.append((name, f"{verdict} ({result.returncode})"))
            print(f"[ {verdict} ] {name} exit {result.returncode} ({seconds:.0f} s) - {log}")
            tail = (result.stdout + result.stderr).strip().splitlines()[-15:]
            for line in tail:
                print(f"         {line}")
        return result

    def record(self, name: str, passed: bool, detail: str = "") -> None:
        self.results.append((name, "ok" if passed else "FAIL"))
        print(f"[{'  ok  ' if passed else ' FAIL '}] {name}{(' - ' + detail) if detail else ''}")

    def note(self, name: str, detail: str) -> None:
        self.results.append((name, "note"))
        print(f"[ note ] {name} - {detail}")

    def failed(self) -> list[str]:
        return [name for name, verdict in self.results if verdict.startswith(("FAIL", "TIMEOUT"))]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--staging", default=str(Path(tempfile.gettempdir()) / "keel sdk smoke"),
                        help="where the prefix, the products and the logs go (default: %%TEMP%%/keel sdk smoke)")
    parser.add_argument("--skip-sdk-build", action="store_true", help="reuse the SDK build tree as it is")
    parser.add_argument("--sdk-build-dir", type=Path, help="override the SDK preset's build directory")
    parser.add_argument("--examples", action="store_true",
                        help="also build and check the example consumers against the installed SDK")
    parser.add_argument("--require-validators", action="store_true",
                        help="fail, rather than skip, when an external format validator is unavailable")
    args = parser.parse_args()

    cmake, ctest = shutil.which("cmake"), shutil.which("ctest")
    if not cmake or not ctest or not shutil.which("cl"):
        print("sdk_smoke: cmake, ctest and cl must be on PATH: run inside scripts\\win-env.cmd")
        return 2
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        print("sdk_smoke: LOCALAPPDATA is not set; the win-msvc-sdk preset builds under it")
        return 2
    sdk_build = (args.sdk_build_dir or Path(local) / "keel-build" / "win-msvc-sdk").resolve()
    staging = Path(args.staging).resolve()
    if staging.is_relative_to(ROOT.resolve()):
        print("sdk_smoke: the staging directory must be outside the source tree - that is the point")
        return 2
    prefix = staging / "Keel SDK"
    products_dir = staging / "products"
    scratch_dirs = (prefix, products_dir, staging / "logs")
    # Resolve every deletion target first. A junction must not redirect cleanup outside staging,
    # nor may the build being reused live in a directory cleanup is about to remove.
    for stale in scratch_dirs:
        if stale.resolve() != stale or sdk_build.is_relative_to(stale):
            print(f"sdk_smoke: unsafe cleanup target: {stale}")
            return 2
        # Nor may it hold anybody's work tree: another session's checkout, or Codex's.
        hazard = cleanup_guard.deletion_hazard(stale, ROOT)
        if hazard is not None:
            print(f"sdk_smoke: will not delete {stale}: {hazard}")
            return 2
    for stale in scratch_dirs:
        shutil.rmtree(stale, ignore_errors=True)
    leg = Leg(staging)
    python = sys.executable

    # ---- 1. the SDK build --------------------------------------------------------------------------
    if not args.skip_sdk_build:
        if leg.run("sdk configure", [cmake, "--preset", "win-msvc-sdk", "-B", str(sdk_build)], cwd=ROOT, timeout=600) is None or leg.failed():
            return summary(leg)
        for configuration in ("Release", "Guarded"):
            leg.run(f"sdk build {configuration}", [cmake, "--build", str(sdk_build), "--config", configuration],
                    cwd=ROOT, timeout=2400)
        if leg.failed():
            return summary(leg)
    leg.run("sdk headers compile alone", [cmake, "--build", str(sdk_build), "--config", "Release",
                                          "--target", "all_verify_interface_header_sets"], cwd=ROOT, timeout=1800)

    # ---- 2. install and audit ----------------------------------------------------------------------
    for configuration in CONFIGURATIONS:
        leg.run(f"sdk install {configuration}", [cmake, "--install", str(sdk_build), "--config", configuration,
                                                 "--prefix", str(prefix)], timeout=600)
    if leg.failed():
        return summary(leg)
    leg.run("sdk install audit", [python, str(ROOT / "scripts" / "sdk_audit.py"), "install", "--prefix", str(prefix),
                                  "--forbid", str(ROOT), "--forbid", str(sdk_build)], timeout=300)
    leg.sdk_version = sdk_version(prefix)
    leg.record("sdk package declares its version", leg.sdk_version is not None, leg.sdk_version or "")

    # ---- 3. products from the installed command line ------------------------------------------------
    installed_cli = prefix / "share" / "keel" / "tools" / "keel" / "keel.py"
    for name, kind, _display, _app in PRODUCTS:
        leg.run(f"keel new {name} --external (installed CLI)",
                [python, str(installed_cli), "new", name, "--kind", kind, "--editor", "--external",
                 "--vendor", "Keel Smoke", "--dir", str(products_dir)], timeout=120)
    if leg.failed():
        return summary(leg)

    guarded(leg, "builtin renderer", check_builtin_renderer, leg, cmake, prefix, products_dir)
    if args.examples:
        for label, check in (("stream sampler", check_stream_sampler), ("rate conversion", check_rate_conversion),
                             ("pitched sampler", check_pitched_sampler), ("curve shaper", check_curve_shaper)):
            guarded(leg, label, check, leg, cmake, prefix, products_dir)

    # ---- 4. build and test each product against the SDK ----------------------------------------------
    for name, _kind, display, app in PRODUCTS:
        snake = "".join(("_" + c.lower()) if c.isupper() else c for c in name).lstrip("_")
        source = products_dir / snake
        build = source / "build"
        if args.examples:
            # Compile new public DSP units in the external consumer, not by reaching into checkout headers.
            shutil.copyfile(ROOT / "scripts/fixtures/adaa_sdk_probe.cpp", source / "adaa_sdk_probe.cpp")
            shutil.copyfile(ROOT / "scripts/fixtures/wave_stream_sdk_probe.cpp", source / "wave_stream_sdk_probe.cpp")
            # Deprecated stable API still compiles with the product's own defaults (warnings as errors), docs/SDK.md §5.
            shutil.copyfile(ROOT / "scripts/fixtures/deprecated_forms_sdk_probe.cpp",
                            source / "deprecated_forms_sdk_probe.cpp")
            with (source / "CMakeLists.txt").open("a", encoding="utf-8") as cmake_file:
                cmake_file.write('\nadd_executable(keel_adaa_sdk_probe adaa_sdk_probe.cpp)\n'
                                 'target_link_libraries(keel_adaa_sdk_probe PRIVATE keel::dsp)\n'
                                 'set_target_properties(keel_adaa_sdk_probe PROPERTIES '
                                  'RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/probes/$<CONFIG>")\n')
                cmake_file.write('\nadd_executable(keel_wave_stream_sdk_probe wave_stream_sdk_probe.cpp)\n'
                                 'target_link_libraries(keel_wave_stream_sdk_probe PRIVATE keel::audiofile)\n'
                                 'set_target_properties(keel_wave_stream_sdk_probe PROPERTIES '
                                 'RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/probes/$<CONFIG>")\n')
                cmake_file.write('\nadd_executable(keel_deprecated_forms_sdk_probe deprecated_forms_sdk_probe.cpp)\n'
                                 'target_link_libraries(keel_deprecated_forms_sdk_probe PRIVATE keel::dsp keel::params '
                                 'keel::processor keel::render)\n'
                                 'keel_target_defaults(keel_deprecated_forms_sdk_probe)\n'
                                 'set_target_properties(keel_deprecated_forms_sdk_probe PROPERTIES '
                                 'RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/probes/$<CONFIG>")\n')
        configured = leg.run(f"{name} configure (find_package only)",
                             [cmake, "-S", str(source), "-B", str(build), "-G", "Ninja Multi-Config",
                              f"-DCMAKE_PREFIX_PATH={prefix}", "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"],
                             timeout=600)
        if configured is None or configured.returncode != 0:
            continue
        for configuration in CONFIGURATIONS:
            built = leg.run(f"{name} build {configuration}", [cmake, "--build", str(build), "--config", configuration],
                            timeout=1800)
            if built is None or built.returncode != 0:
                continue
            leg.run(f"{name} tests {configuration}", [ctest, "--test-dir", str(build), "-C", configuration,
                                                      "--output-on-failure"], timeout=900)
            if args.examples:
                leg.run(f"{name} ADAA DSP {configuration}",
                        [str(build / "probes" / configuration / "keel_adaa_sdk_probe.exe")])
                leg.run(f"{name} deprecated forms with the product's defaults {configuration}",
                        [str(build / "probes" / configuration / "keel_deprecated_forms_sdk_probe.exe")])
                leg.run(f"{name} streaming WAVE {configuration}",
                        [str(build / "probes" / configuration / "keel_wave_stream_sdk_probe.exe"),
                         str(build / "probes" / configuration / "stream fixture.wav")])
            guarded(leg, f"{name} {configuration} renderer", check_render_tool, leg, installed_cli, source, build,
                    name, configuration)

            # ---- 5. what came out -------------------------------------------------------------------
            clap = build / "plugins" / configuration / f"{display}.clap"
            vst3_bundle = build / "plugins" / configuration / f"{display}.vst3"
            vst3 = vst3_bundle / "Contents" / "x86_64-win" / f"{display}.vst3"
            exe = build / "apps" / configuration / f"{app}.exe"
            missing = [p for p in (clap, vst3, exe) if not p.is_file()]
            leg.record(f"{name} {configuration} artifacts", not missing,
                       "missing " + ", ".join(p.name for p in missing) if missing else "clap, vst3, app")
            if missing:
                continue
            guarded(leg, f"{name} {configuration} moduleinfo", check_module_info, leg, cmake, installed_cli, build,
                    name, snake, display, configuration)
            # A shipped configuration names no machine path; Guarded is a developer configuration whose
            # checks carry __FILE__, so its findings are reported rather than failed (docs/SDK.md).
            audit = [python, str(ROOT / "scripts" / "sdk_audit.py"), "binaries", str(clap), str(vst3), str(exe),
                     "--forbid", str(ROOT), "--forbid", str(sdk_build), "--forbid", str(prefix)]
            if configuration != "Release":
                audit.append("--report-only")
                leg.run(f"{name} {configuration} artifacts path report (not gated)", audit, timeout=300,
                        informational=True)
            else:
                leg.run(f"{name} {configuration} artifacts name no source path", audit, timeout=300)
            if configuration == "Release":
                leg.run(f"{name} app --help", [str(exe), "--help"], timeout=60)
                unavailable = () if args.require_validators else (3,)
                leg.run(f"{name} VST3 validator", [python, str(prefix / "share/keel/scripts/validate_vst3.py"), str(vst3_bundle)],
                        timeout=900, required=True, skip_codes=unavailable)
                clap_run = leg.run(f"{name} clap-validator", [python, str(prefix / "share/keel/scripts/validate_clap.py"), str(clap)],
                                   timeout=900, required=True, skip_codes=unavailable)
                warnings = re.search(r"(\d+) warnings", clap_run.stdout) if clap_run is not None else None
                if warnings and int(warnings.group(1)) > 0:
                    leg.note(f"{name} clap-validator warnings", f"{warnings.group(1)} reported; read the step's log")
                guarded(leg, f"{name} installer", check_installer, leg, installed_cli, build, name, display, app)

    guarded(leg, "metadata without renderer", check_metadata_without_renderer, leg, cmake, prefix,
            products_dir / "smoke_effect")
    return summary(leg)


def guarded(leg: Leg, label: str, check, *arguments) -> None:
    """Runs one group of checks. An exception in it - a file a step did not write, output that does not
    parse - is recorded as that group's failure, and the leg goes on to the next group."""
    try:
        check(*arguments)
    except (OSError, ValueError, KeyError, TypeError, IndexError, struct.error, zipfile.BadZipFile) as error:
        leg.record(f"{label} checks completed", False, f"{type(error).__name__}: {error}")


def sdk_version(prefix: Path) -> str | None:
    """The version the installed package declares, read from its version file rather than written here."""
    try:
        declared = (prefix / "lib/cmake/Keel/KeelConfigVersion.cmake").read_text(encoding="utf-8")
    except OSError:
        return None
    found = re.search(r'set\(PACKAGE_VERSION "([^"]+)"\)', declared)
    return found.group(1) if found else None


def check_metadata_without_renderer(leg: Leg, cmake: str, prefix: Path, source: Path) -> None:
    """A single-config product needs bundle metadata even when renderer and tests are disabled."""
    build = source / "build-metadata-only"
    configured = leg.run("metadata-only configure (Ninja, no renderer or tests)",
                         [cmake, "-S", str(source), "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                          f"-DCMAKE_PREFIX_PATH={prefix}", "-DCMAKE_CXX_COMPILER=cl",
                          "-DKEEL_BUILD_TOOLS=OFF", "-DKEEL_BUILD_TESTS=OFF"], timeout=600)
    if configured is None or configured.returncode != 0:
        return
    built = leg.run("metadata-only build VST3 target", [cmake, "--build", str(build), "--target", "keel_smoke_effect_vst3"],
                    timeout=600)
    if built is None or built.returncode != 0:
        return
    bundle = build / "plugins/Release/Smoke Effect.vst3"
    metadata = bundle / "Contents/Resources/moduleinfo.json"
    leg.record("metadata exists without renderer", metadata.is_file() and not (build / "tools/Release/keel-render.exe").exists())
    leg.run("metadata-only factory check", [str(build / "tools/Release/keel-vst3-info.exe"), "--check",
                                           str(bundle / "Contents/x86_64-win/Smoke Effect.vst3"), str(metadata)], timeout=60)


def check_module_info(leg: Leg, cmake: str, cli: Path, build: Path, name: str, snake: str,
                      display: str, configuration: str) -> None:
    """Metadata must ship, match the factory, and be repaired by building only the plug-in target."""
    bundle = build / "plugins" / configuration / f"{display}.vst3"
    binary = bundle / "Contents/x86_64-win" / f"{display}.vst3"
    manifest = bundle / "Contents/Resources/moduleinfo.json"
    tool = build / "tools" / configuration / "keel-vst3-info.exe"
    label = f"{name} {configuration} moduleinfo"
    leg.record(f"{label} exists", manifest.is_file() and tool.is_file())
    if not manifest.is_file() or not tool.is_file():
        return
    content = manifest.read_bytes()
    info = json.loads(content)
    classes = info.get("Classes", [])
    leg.record(f"{label} product identity", info.get("Name") == display and info.get("Version") == "0.1.0"
               and len(classes) == 1 and classes[0].get("Name") == display
               and classes[0].get("Vendor") == "Keel Smoke")
    leg.run(f"{label} matches factory", [str(tool), "--check", str(binary), str(manifest)], timeout=60)
    # This exact generated file is in the smoke leg's checked staging tree, not in the SDK or checkout.
    manifest.unlink()
    rebuilt = leg.run(f"{label} rebuild missing file", [cmake, "--build", str(build), "--config", configuration,
                                                      "--target", f"keel_{snake}_vst3"], timeout=600)
    leg.record(f"{label} restored identically", rebuilt is not None and rebuilt.returncode == 0
               and manifest.is_file() and manifest.read_bytes() == content)
    if configuration == "Release":
        destination = build / "package"
        packaged = leg.run(f"{label} package", [sys.executable, str(cli), "package", display, "--version", "0.1.0",
                                               "--build-dir", str(build), "--config", configuration,
                                               "--out", str(destination)], timeout=120)
        if packaged is not None and packaged.returncode == 0:
            archives = list(destination.glob("*.zip"))
            if len(archives) == 1:
                relative = f"{display}.vst3/Contents/Resources/moduleinfo.json"
                with zipfile.ZipFile(archives[0]) as archive:
                    packaged_manifest = json.loads(archive.read("manifest.json"))
                    recorded = any(entry["path"] == relative for entry in packaged_manifest["files"])
                    leg.record(f"{label} included in package", recorded and archive.read(relative) == content)
            else:
                leg.record(f"{label} included in package", False, "expected one package archive")


def check_installer(leg: Leg, cli: Path, build: Path, name: str, display: str, app: str) -> None:
    """The Setup program the installed CLI builds from the SDK's installer sources installs the product under
    a test root, and its uninstaller removes what it installed (docs/INSTALLER.md)."""
    label = f"{name} installer"
    destination = build / "installer"
    packaged = leg.run(f"{label} package", [sys.executable, str(cli), "package", display, "--app", app, "--installer",
                                            "--build-dir", str(build), "--config", "Release", "--out", str(destination)],
                       timeout=900)
    setups = sorted(destination.glob("*-setup.exe"))
    built = packaged is not None and packaged.returncode == 0 and len(setups) == 1
    leg.record(f"{label} built", built, ", ".join(p.name for p in setups) or "no Setup program")
    if not built:
        return
    root = build / "installer root"
    if root.exists():
        shutil.rmtree(root)
    leg.run(f"{label} installs", [str(setups[0]), "/quiet", f"/root={root}"], timeout=300)
    vst3 = root / "Common Files" / "VST3" / f"{display}.vst3"
    clap = root / "Common Files" / "CLAP" / f"{display}.clap"
    records = list((root / "Program Files").glob(f"*/{display}/install-record.txt"))
    product = records[0].parent if len(records) == 1 else None
    uninstaller = product / f"Uninstall {display}.exe" if product else None
    placed = (product is not None and (vst3 / "Contents" / "x86_64-win" / f"{display}.vst3").is_file() and clap.is_file()
              and (product / f"{app}.exe").is_file() and uninstaller.is_file())
    leg.record(f"{label} placed both formats, the app and the uninstaller", placed, str(product or "no install record"))
    if not placed:
        return
    copy = build / "installer uninstall.exe"
    shutil.copyfile(uninstaller, copy)
    leg.run(f"{label} uninstalls", [str(copy), "/quiet", f"/root={root}", f"/from={product}"], timeout=300)
    leftovers = [p for p in (vst3, clap, product) if p.exists()]
    leg.record(f"{label} removed what it installed", not leftovers, ", ".join(str(p) for p in leftovers))


def check_builtin_renderer(leg: Leg, cmake: str, prefix: Path, products_dir: Path) -> None:
    """No product registrations, a subdirectory call, and a single-configuration generator."""
    source = products_dir / "renderer_only"
    host = source / "host"
    host.mkdir(parents=True)
    (source / "CMakeLists.txt").write_text(
        'cmake_minimum_required(VERSION 3.28)\nproject(renderer_only LANGUAGES CXX)\n'
        'find_package(Keel CONFIG REQUIRED)\nkeel_configure_project()\nadd_subdirectory(host)\n', encoding="utf-8")
    (host / "CMakeLists.txt").write_text('keel_add_render_tool(keel_render_tool)\n', encoding="utf-8")
    build = source / "build"
    configured = leg.run("builtin renderer configure (Ninja, subdirectory)",
                         [cmake, "-S", str(source), "-B", str(build), "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                          f"-DCMAKE_PREFIX_PATH={prefix}", "-DCMAKE_CXX_COMPILER=cl"], timeout=600)
    if configured is None or configured.returncode != 0:
        return
    built = leg.run("builtin renderer build", [cmake, "--build", str(build)], timeout=600)
    if built is not None and built.returncode == 0:
        listing = leg.run("builtin renderer list", [str(build / "tools/Release/keel-render.exe"), "--list"])
        names = {line.split()[0] for line in listing.stdout.splitlines() if line.strip()} if listing else set()
        leg.record("builtin renderer needs no products", names == {"keel.Gain", "keel.Noise", "keel.Echo"})

    # Misordering used to silently omit a product. It must be an actionable configure error.
    for case, extra, message in (
        ("late registration", 'keel_register_render_model(keel::render HEADER keel/render/registry.hpp '
         'FUNCTION keel::render::registerBuiltinModels)\n', "register all models before"),
        ("duplicate renderer", 'keel_add_render_tool(second_tool)\n', "already has a renderer"),
    ):
        (host / "CMakeLists.txt").write_text('keel_add_render_tool(keel_render_tool)\n' + extra, encoding="utf-8")
        result = leg.run(f"renderer rejects {case}", [cmake, "-S", str(source), "-B", str(build)], ok_codes=(1,))
        leg.record(f"{case} diagnostic", result is not None and message in result.stdout + result.stderr)
    (host / "CMakeLists.txt").write_text('keel_add_render_tool(keel_render_tool)\n', encoding="utf-8")


def check_stream_sampler(leg: Leg, cmake: str, prefix: Path, products_dir: Path) -> None:
    """Build the installed example itself, outside the checkout, and compare audible renders."""
    # The sampler's API is experimental, so the SDK does not install this example: it is copied from
    # the checkout and built against the installed SDK alone (docs/STREAM_SAMPLER.md).
    source = products_dir / "stream_sampler"
    shutil.copytree(ROOT / "examples/stream_sampler", source)
    build = source / "build"
    configured = leg.run("stream sampler configure", [cmake, "-S", str(source), "-B", str(build),
                         "-G", "Ninja Multi-Config", f"-DCMAKE_PREFIX_PATH={prefix}",
                         "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"], timeout=600)
    if configured is None or configured.returncode != 0:
        return
    fixture = source / "input fixture.wav"
    payload = b"".join(struct.pack("<ff", 0.4 * math.sin(2 * math.pi * 220 * f / 48000),
                                   0.3 * math.sin(2 * math.pi * 330 * f / 48000)) for f in range(48000))
    fixture.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(payload)) + b"WAVEfmt "
                        + struct.pack("<IHHIIHH", 16, 3, 2, 48000, 384000, 8, 32)
                        + b"data" + struct.pack("<I", len(payload)) + payload)
    for configuration in CONFIGURATIONS:
        label = f"stream sampler {configuration}"
        built = leg.run(f"{label} build", [cmake, "--build", str(build), "--config", configuration], timeout=600)
        if built is None or built.returncode != 0:
            continue
        exe = build / configuration / "keel-stream-sampler.exe"
        outputs = [source / f"{configuration}-{block}.wav" for block in (512, 31)]
        for block, output in zip((512, 31), outputs):
            leg.run(f"{label} render {block}", [str(exe), str(fixture), str(output), str(block)], timeout=120)
        if not all(path.is_file() for path in outputs):
            leg.record(f"{label} output files", False)
            continue
        original = outputs[0].read_bytes()
        leg.record(f"{label} block-plan replay", original == outputs[1].read_bytes())
        at, samples, format_ok = 12, [], False
        while at + 8 <= len(original):
            tag, count = struct.unpack_from("<4sI", original, at)
            body = original[at + 8:at + 8 + count]
            if tag == b"fmt " and len(body) >= 16:
                coding, channels, rate, _, alignment, bits = struct.unpack_from("<HHIIHH", body)
                format_ok = (coding, channels, rate, alignment, bits) == (3, 2, 48000, 8, 32)
            if tag == b"data" and len(body) == count and count % 4 == 0:
                samples = [v[0] for v in struct.iter_unpack("<f", body)]
            at += 8 + count + (count & 1)
        leg.record(f"{label} audible finite native-rate output", format_ok and len(samples) == 144000 * 2
                   and all(math.isfinite(v) for v in samples) and max(map(abs, samples), default=0) > 0.01
                   and all(v == 0 for v in samples[-48000:]))
        refused = leg.run(f"{label} existing output refused", [str(exe), str(fixture), str(outputs[0])], ok_codes=(3,))
        leg.record(f"{label} output preserved", refused is not None and "output must be a new file" in refused.stderr
                   and outputs[0].read_bytes() == original)
        leg.run(f"{label} invalid block refused", [str(exe), str(fixture), str(source / "invalid.wav"), "0"], ok_codes=(2,))


def check_rate_conversion(leg: Leg, cmake: str, prefix: Path, products_dir: Path) -> None:
    """Installed consumer: real rate change, suppression of an out-of-band source tone, replay."""
    installed = prefix / "share/keel/examples/rate_convert"
    present = all((installed / name).is_file() for name in ("CMakeLists.txt", "main.cpp", "README.md"))
    leg.record("rate conversion example installed", present)
    if not present:
        return
    source = products_dir / "rate_convert"
    shutil.copytree(installed, source)
    build = source / "build"
    configured = leg.run("rate conversion configure", [cmake, "-S", str(source), "-B", str(build),
                         "-G", "Ninja Multi-Config", f"-DCMAKE_PREFIX_PATH={prefix}",
                         "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"], timeout=600)
    if configured is None or configured.returncode != 0:
        return
    fixture = source / "input fixture.wav"
    payload = b"".join(struct.pack("<ff", 0.4 * math.sin(2 * math.pi * 220 * f / 96000)
                                   + 0.4 * math.sin(2 * math.pi * 30000 * f / 96000),
                                   0.3 * math.sin(2 * math.pi * 330 * f / 96000)) for f in range(9600))
    fixture.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(payload)) + b"WAVEfmt "
                        + struct.pack("<IHHIIHH", 16, 3, 2, 96000, 768000, 8, 32)
                        + b"data" + struct.pack("<I", len(payload)) + payload)
    for configuration in CONFIGURATIONS:
        label = f"rate conversion {configuration}"
        built = leg.run(f"{label} build", [cmake, "--build", str(build), "--config", configuration], timeout=600)
        if built is None or built.returncode != 0:
            continue
        exe = build / configuration / "keel-rate-convert.exe"
        outputs = [source / f"{configuration}-{block}.wav" for block in (512, 31)]
        for block, output in zip((512, 31), outputs):
            leg.run(f"{label} render {block}", [str(exe), str(fixture), str(output), "44100", str(block)], timeout=120)
        if not all(path.is_file() for path in outputs):
            leg.record(f"{label} output files", False)
            continue
        original = outputs[0].read_bytes()
        leg.record(f"{label} exact replay", original == outputs[1].read_bytes())
        chunks = {}
        at = 12
        while at + 8 <= len(original):
            tag, size = struct.unpack_from("<4sI", original, at)
            chunks[tag] = original[at + 8:at + 8 + size]
            at += 8 + size + size % 2
        fmt = struct.unpack_from("<HHIIHH", chunks.get(b"fmt ", b"\0" * 16))
        data = chunks.get(b"data", b"")
        samples = struct.unpack(f"<{len(data) // 4}f", data)
        correct = original[:4] == b"RIFF" and fmt == (3, 2, 44100, 352800, 8, 32) and len(samples) == 8820
        if correct:
            errors = [abs(samples[2 * f + c] - amplitude * math.sin(2 * math.pi * frequency * f / 44100))
                      for f in range(256, 4410 - 256) for c, amplitude, frequency in ((0, 0.4, 220), (1, 0.3, 330))]
            correct = all(math.isfinite(v) for v in samples) and max(errors) < 1e-5
        leg.record(f"{label} duration channels and alias rejection", correct)
        refused = leg.run(f"{label} existing output refused", [str(exe), str(fixture), str(outputs[0]), "44100"], ok_codes=(3,))
        leg.record(f"{label} output preserved", refused is not None and "output must be a new file" in refused.stderr
                   and outputs[0].read_bytes() == original)
        invalid = source / f"{configuration}-invalid.wav"
        leg.run(f"{label} invalid block refused", [str(exe), str(fixture), str(invalid), "44100", "0"], ok_codes=(2,))
        leg.run(f"{label} unsupported ratio refused", [str(exe), str(fixture), str(invalid), "8000"], ok_codes=(4,))
        leg.record(f"{label} invalid request creates no output", not invalid.exists())


def check_pitched_sampler(leg: Leg, cmake: str, prefix: Path, products_dir: Path) -> None:
    """Installed pitched voices: 48k assets at 44.1k, known frequencies and sample-exact replay."""
    # An experimental API's example, like the stream sampler: copied from the checkout, built against the SDK.
    source = products_dir / "pitched_sampler"
    shutil.copytree(ROOT / "examples/pitched_sampler", source)
    build = source / "build"
    configured = leg.run("pitched sampler configure", [cmake, "-S", str(source), "-B", str(build),
                         "-G", "Ninja Multi-Config", f"-DCMAKE_PREFIX_PATH={prefix}",
                         "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"], timeout=600)
    if configured is None or configured.returncode != 0:
        return
    fixture = source / "input fixture.wav"
    payload = b"".join(struct.pack("<ff", 0.4 * math.sin(2 * math.pi * 220 * f / 48000),
                                   0.3 * math.sin(2 * math.pi * 330 * f / 48000)) for f in range(48000))
    fixture.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(payload)) + b"WAVEfmt "
                        + struct.pack("<IHHIIHH", 16, 3, 2, 48000, 384000, 8, 32)
                        + b"data" + struct.pack("<I", len(payload)) + payload)
    for configuration in CONFIGURATIONS:
        label = f"pitched sampler {configuration}"
        built = leg.run(f"{label} build", [cmake, "--build", str(build), "--config", configuration], timeout=600)
        if built is None or built.returncode != 0:
            continue
        exe = build / configuration / "keel-pitched-sampler.exe"
        outputs = [source / f"{configuration}-{block}.wav" for block in (512, 31)]
        for block, output in zip((512, 31), outputs):
            leg.run(f"{label} render {block}", [str(exe), str(fixture), str(output), str(block)], timeout=120)
        if not all(path.is_file() for path in outputs):
            leg.record(f"{label} output files", False)
            continue
        original = outputs[0].read_bytes()
        leg.record(f"{label} exact replay", original == outputs[1].read_bytes())
        chunks = {}
        at = 12
        while at + 8 <= len(original):
            tag, size = struct.unpack_from("<4sI", original, at)
            chunks[tag] = original[at + 8:at + 8 + size]
            at += 8 + size + size % 2
        fmt = struct.unpack_from("<HHIIHH", chunks.get(b"fmt ", b"\0" * 16))
        data = chunks.get(b"data", b"")
        samples = struct.unpack(f"<{len(data) // 4}f", data)
        correct = original[:4] == b"RIFF" and fmt == (3, 2, 44100, 352800, 8, 32) and len(samples) == 264600
        if correct:
            errors = []
            for note, semitones in enumerate((0, 4, 7)):
                pitch = math.floor(2 ** (semitones / 12) * 16384 + 0.5) / 16384
                for frame in range(512, 32000, 11):
                    for channel, amplitude, frequency in ((0, 0.2, 220), (1, 0.15, 330)):
                        expected = amplitude * math.sin(2 * math.pi * frequency * pitch * frame / 44100)
                        errors.append(abs(samples[2 * (note * 44100 + frame) + channel] - expected))
            correct = all(math.isfinite(v) for v in samples) and max(errors) < 2e-5 \
                and all(v == 0 for v in samples[-8820:])
        leg.record(f"{label} note pitch channels and output duration", correct)
        refused = leg.run(f"{label} existing output refused", [str(exe), str(fixture), str(outputs[0])], ok_codes=(3,))
        leg.record(f"{label} output preserved", refused is not None and "output must be a new file" in refused.stderr
                   and outputs[0].read_bytes() == original)
        leg.run(f"{label} invalid block refused", [str(exe), str(fixture), str(source / "invalid.wav"), "0"], ok_codes=(2,))

        # A short ramp forces many overlaps during every note. Its C-note period after a
        # 128-source-frame overlap is 384 source frames, or 1764 output frames per five loops.
        ramp = source / f"{configuration}-loop-input.wav"
        payload = b"".join(struct.pack("<ff", 0.8 * f / 512 - 0.4, 0.3 - 0.6 * f / 512)
                            for f in range(512))
        ramp.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(payload)) + b"WAVEfmt "
                         + struct.pack("<IHHIIHH", 16, 3, 2, 48000, 384000, 8, 32)
                         + b"data" + struct.pack("<I", len(payload)) + payload)
        fades = [source / f"{configuration}-crossfade-{block}.wav" for block in (512, 31)]
        for block, output in zip((512, 31), fades):
            leg.run(f"{label} crossfade render {block}",
                    [str(exe), str(ramp), str(output), str(block), "128"], timeout=120)
        if all(path.is_file() for path in fades):
            original_fade = fades[0].read_bytes()
            leg.record(f"{label} crossfade exact replay", original_fade == fades[1].read_bytes())
            chunks = {}
            at = 12
            while at + 8 <= len(original_fade):
                tag, size = struct.unpack_from("<4sI", original_fade, at)
                chunks[tag] = original_fade[at + 8:at + 8 + size]
                at += 8 + size + size % 2
            fmt = struct.unpack_from("<HHIIHH", chunks.get(b"fmt ", b"\0" * 16))
            data = chunks.get(b"data", b"")
            samples = struct.unpack(f"<{len(data) // 4}f", data)
            periodic = fmt == (3, 2, 44100, 352800, 8, 32) and len(samples) == 264600
            if periodic:
                periodic = all(math.isfinite(v) for v in samples) \
                    and max(abs(v) for v in samples[4000:40000]) > 0.1 \
                    and all(abs(samples[2 * f + c] - samples[2 * (f + 1764) + c]) < 1e-7
                            for f in range(2000, 28000, 7) for c in (0, 1)) \
                    and all(v == 0 for v in samples[-8820:])
            leg.record(f"{label} crossfade shortened period and stereo output", periodic)
        else:
            leg.record(f"{label} crossfade output files", False)
        leg.run(f"{label} malformed crossfade refused",
                [str(exe), str(ramp), str(source / "invalid-fade.wav"), "512", "-1"], ok_codes=(2,))
        leg.run(f"{label} oversized crossfade refused",
                [str(exe), str(ramp), str(source / "oversized-fade.wav"), "512", "257"], ok_codes=(4,))


def check_curve_shaper(leg: Leg, cmake: str, prefix: Path, products_dir: Path) -> None:
    """A user-supplied curve, independent integral reference and exact external SDK replay."""
    from fixtures.shaping_reference import render as shaping_reference  # only this group needs a fixture
    installed = prefix / "share/keel/examples/curve_shaper"
    present = all((installed / name).is_file() for name in ("CMakeLists.txt", "main.cpp", "shaping_path.hpp", "README.md", "fold.txt"))
    leg.record("curve shaper example installed", present)
    if not present:
        return
    source = products_dir / "curve_shaper"
    shutil.copytree(installed, source)
    build = source / "build"
    configured = leg.run("curve shaper configure", [cmake, "-S", str(source), "-B", str(build),
                         "-G", "Ninja Multi-Config", f"-DCMAKE_PREFIX_PATH={prefix}",
                         "-DCMAKE_C_COMPILER=cl", "-DCMAKE_CXX_COMPILER=cl"], timeout=600)
    if configured is None or configured.returncode != 0:
        return
    frames = 8197
    payload = b"".join(struct.pack("<ff", 0.8 * math.sin(2 * math.pi * 1733 * f / 48000),
                                   0.6 * math.cos(2 * math.pi * 2791 * f / 48000)) for f in range(frames))
    fixture = source / "input fixture.wav"
    fixture.write_bytes(b"RIFF" + struct.pack("<I", 36 + len(payload)) + b"WAVEfmt "
                        + struct.pack("<IHHIIHH", 16, 3, 2, 48000, 384000, 8, 32)
                        + b"data" + struct.pack("<I", len(payload)) + payload)
    inputs = struct.unpack(f"<{frames * 2}f", payload)
    points = [(-3, -1), (-1, 1), (0, 0), (1, -1), (3, 1)]
    def value(x):
        if x <= points[0][0]:
            return points[0][1]
        for (a, ya), (b, yb) in zip(points, points[1:]):
            if x <= b:
                return ya + (yb - ya) * ((x - a) / (b - a))
        return points[-1][1]
    def average(a, b):
        if a == b:
            return value(a)
        times = sorted([0, 1] + [(x-a)/(b-a) for x, _ in points if 0 < (x-a)/(b-a) < 1])
        return sum((hi-lo) * value((1-(lo+hi)/2)*a + (lo+hi)/2*b) for lo, hi in zip(times, times[1:]))
    expected = []
    previous = [0, 0]
    for f in range(frames):
        for c in range(2):
            x = inputs[2*f+c]*4
            expected.append(average(previous[c], x))
            previous[c] = x
    # Independent Hermite/Simpson oracle for the cubic folder. Interior tangents
    # are exactly 0,-1,0; endpoint tangents are zero. No Bezier/Gauss implementation.
    slopes = [0, 0, -1, 0, 0]
    def cubic_value(x):
        if x <= points[0][0]:
            return points[0][1]
        for i, ((a, ya), (b, yb)) in enumerate(zip(points, points[1:])):
            if x <= b:
                t = (x-a)/(b-a)
                return (2*t**3-3*t*t+1)*ya + (t**3-2*t*t+t)*(b-a)*slopes[i] \
                    + (-2*t**3+3*t*t)*yb + (t**3-t*t)*(b-a)*slopes[i+1]
        return points[-1][1]
    def cubic_average(a, b):
        if a == b:
            return cubic_value(a)
        times = sorted([0, 1] + [(x-a)/(b-a) for x, _ in points if 0 < (x-a)/(b-a) < 1])
        def at(t):
            return cubic_value((1-t)*a+t*b)
        return sum((hi-lo)*(at(lo)+4*at((lo+hi)/2)+at(hi))/6 for lo, hi in zip(times, times[1:]))
    cubic_expected = []
    previous = [0, 0]
    for f in range(frames):
        for c in range(2):
            x = inputs[2*f+c]*4
            cubic_expected.append(cubic_average(previous[c], x))
            previous[c] = x
    modes = [(1, False), (2, False), (2, True), (4, False), (4, True)]
    references = {(factor, adaa): shaping_reference(inputs, 2, factor, 4, cubic_value, cubic_average, adaa)
                  for factor, adaa in modes}
    excessive = source / "excessive source.wav"
    excessive.write_bytes(fixture.read_bytes()[:44] + struct.pack("<f", 65) + payload[4:])
    invalid = source / "invalid curve.txt"
    invalid.write_text("-1 -1\n-1 1\n", encoding="ascii")
    for configuration in CONFIGURATIONS:
        label = f"curve shaper {configuration}"
        built = leg.run(f"{label} build", [cmake, "--build", str(build), "--config", configuration], timeout=600)
        if built is None or built.returncode != 0:
            continue
        exe = build / configuration / "keel-curve-shaper.exe"
        outputs = [source / f"{configuration}-{block}.wav" for block in (512, 31)]
        for block, output in zip((512, 31), outputs):
            leg.run(f"{label} render {block}",
                    [str(exe), str(fixture), str(output), str(source / "fold.txt"), "4", str(block)])
        if not all(path.is_file() for path in outputs):
            leg.record(f"{label} output files", False)
            continue
        original = outputs[0].read_bytes()
        leg.record(f"{label} exact replay", original == outputs[1].read_bytes())
        chunks = {}
        at = 12
        while at + 8 <= len(original):
            tag, size = struct.unpack_from("<4sI", original, at)
            chunks[tag] = original[at + 8:at + 8 + size]
            at += 8 + size + size % 2
        fmt = struct.unpack_from("<HHIIHH", chunks.get(b"fmt ", b"\0" * 16))
        data = chunks.get(b"data", b"")
        samples = struct.unpack(f"<{len(data) // 4}f", data)
        correct = fmt == (3, 2, 48000, 384000, 8, 32) and len(samples) == frames * 2
        if correct:
            correct = all(math.isfinite(v) for v in samples) \
                and max(abs(a-b) for a, b in zip(samples, expected)) < 1e-7 \
                and max(abs(v) for v in samples) > 0.5
        leg.record(f"{label} independent stereo curve integral", correct)
        leg.run(f"{label} invalid curve refused",
                [str(exe), str(fixture), str(source / "invalid.wav"), str(invalid)], ok_codes=(4,))
        refused = leg.run(f"{label} existing output refused",
                          [str(exe), str(fixture), str(outputs[0]), str(source / "fold.txt")], ok_codes=(3,))
        leg.record(f"{label} output preserved", refused is not None and outputs[0].read_bytes() == original)
        leg.run(f"{label} invalid drive refused",
                [str(exe), str(fixture), str(source / "invalid-drive.wav"), str(source / "fold.txt"), "nan"], ok_codes=(2,))


        cubic_outputs = [source / f"{configuration}-cubic-{block}.wav" for block in (512, 31)]
        for block, output in zip((512, 31), cubic_outputs):
            leg.run(f"{label} cubic render {block}",
                    [str(exe), str(fixture), str(output), str(source / "fold.txt"), "4", str(block), "cubic"])
        if all(path.is_file() for path in cubic_outputs):
            cubic_bytes = cubic_outputs[0].read_bytes()
            leg.record(f"{label} cubic exact replay", cubic_bytes == cubic_outputs[1].read_bytes())
            chunks = {}
            at = 12
            while at + 8 <= len(cubic_bytes):
                tag, size = struct.unpack_from("<4sI", cubic_bytes, at)
                chunks[tag] = cubic_bytes[at + 8:at + 8 + size]
                at += 8 + size + size % 2
            data = chunks.get(b"data", b"")
            samples = struct.unpack(f"<{len(data) // 4}f", data)
            correct = struct.unpack_from("<HHIIHH", chunks.get(b"fmt ", b"\0" * 16)) == (3, 2, 48000, 384000, 8, 32) \
                and len(samples) == len(cubic_expected) and all(math.isfinite(v) for v in samples)
            if correct:
                correct = max(abs(a-b) for a, b in zip(samples, cubic_expected)) < 1e-7
            leg.record(f"{label} independent stereo cubic integral", correct)
        else:
            leg.record(f"{label} cubic output files", False)
        leg.run(f"{label} cubic invalid curve refused",
                [str(exe), str(fixture), str(source / "invalid-cubic.wav"), str(invalid), "4", "31", "cubic"], ok_codes=(4,))
        leg.run(f"{label} invalid interpolation refused",
                [str(exe), str(fixture), str(source / "invalid-mode.wav"), str(source / "fold.txt"), "4", "31", "spline"], ok_codes=(2,))


        for factor, adaa in modes:
            method = "adaa" if adaa else "memoryless"
            mode = f"{factor}x-{method}"
            paths = [source / f"{configuration}-{mode}-{block}.wav" for block in (512, 31)]
            renders = []
            for block, output in zip((512, 31), paths):
                renders.append(leg.run(f"{label} {mode} render {block}",
                    [str(exe), str(fixture), str(output), str(source / "fold.txt"), "4", str(block), "cubic", str(factor), method]))
            if not all(path.is_file() for path in paths):
                leg.record(f"{label} {mode} output files", False)
                continue
            rendered = paths[0].read_bytes()
            leg.record(f"{label} {mode} exact replay", rendered == paths[1].read_bytes())
            chunks = {}
            at = 12
            while at + 8 <= len(rendered):
                tag, size = struct.unpack_from("<4sI", rendered, at)
                chunks[tag] = rendered[at + 8:at + 8 + size]
                at += 8 + size + size % 2
            data = chunks.get(b"data", b"")
            samples = struct.unpack(f"<{len(data) // 4}f", data)
            correct = struct.unpack_from("<HHIIHH", chunks.get(b"fmt ", b"\0" * 16)) == (3, 2, 48000, 384000, 8, 32) \
                and len(samples) == len(inputs) and all(math.isfinite(v) for v in samples)
            if correct:
                correct = max(abs(a-b) for a, b in zip(samples, references[factor, adaa])) < 2e-5
            leg.record(f"{label} {mode} independent dense FIR reference", correct)
            delay = {1: 0, 2: 31, 4: 47}[factor] + (0.5/factor if adaa else 0)
            leg.record(f"{label} {mode} nominal delay disclosed",
                       all(result is not None and f"nominal delay {delay:.6f} samples" in result.stdout for result in renders))
        leg.run(f"{label} invalid factor refused",
                [str(exe), str(fixture), str(source / "invalid-factor.wav"), str(source / "fold.txt"), "4", "31", "cubic", "3"], ok_codes=(2,))
        leg.run(f"{label} invalid method refused",
                [str(exe), str(fixture), str(source / "invalid-method.wav"), str(source / "fold.txt"), "4", "31", "cubic", "2", "unknown"], ok_codes=(2,))
        leg.run(f"{label} excessive oversampled source refused",
                [str(exe), str(excessive), str(source / "excessive-output.wav"), str(source / "fold.txt"), "4", "31", "cubic", "4"], ok_codes=(4,))


def check_render_tool(leg: Leg, cli: Path, source: Path, build: Path, name: str, configuration: str) -> None:
    """Exercise the installed CLI from the product directory, with no checkout environment.

    The product's registration must survive both the Guarded link and Release LTO. Profiling
    supplies real input/notes, so rendering and the guard checks cannot pass by processing silence.
    """
    model = f"keel-smoke.{name}"
    label = f"{name} {configuration}"
    common = ["--build-dir", str(build), "--config", configuration]

    def command(step: str, *arguments: str) -> subprocess.CompletedProcess | None:
        return leg.run(f"{label} {step}", [sys.executable, str(cli), *arguments, *common], cwd=source, timeout=120)

    listing = command("params list", "params", "list")
    names = {line.split()[0] for line in listing.stdout.splitlines() if line.strip()} if listing else set()
    leg.record(f"{label} registry is isolated", names == {model, "keel.Gain", "keel.Noise", "keel.Echo"})

    params = command("params export", "params", "export", model, "--format", "json")
    if params is not None and params.returncode == 0:
        info = json.loads(params.stdout)
        leg.record(f"{label} parameter table", info.get("model") == model and bool(info.get("parameters")))
        snake = source.name
        controls = ([f"{snake}.gain", f"{snake}.tone"] if name == "SmokeEffect" else
                    [f"{snake}.level", f"{snake}.waveform", f"{snake}.attack", f"{snake}.release"])
        leg.record(f"{label} controller pages", info.get("controllerPages") == [
            {"id": 1, "name": "Main", "section": "", "parameters": controls + [None] * (8 - len(controls))}])
        page_expectations = build / f"controller-pages-{configuration}.json"
        page_expectations.write_text(json.dumps(info), encoding="utf-8")
        display = next(display for product, _, display, _ in PRODUCTS if product == name)
        leg.run(f"{label} CLAP controller ABI", [sys.executable, str(ROOT / "scripts/clap_pages_probe.py"),
                str(build / "plugins" / configuration / f"{display}.clap"), str(page_expectations)], timeout=60)

    evidence = build / "evidence" / configuration
    validated = command("validate offline", "validate", model, "--no-clap", "--no-vst3",
                        "--cycles", "5", "--report", str(evidence))
    if validated is not None and validated.returncode == 0:
        report = json.loads((evidence / "report.json").read_text(encoding="utf-8"))
        leg.record(f"{label} validation evidence", report["status"] == "partial"
                   and report["counts"] == {"pass": 1, "fail": 0, "skip": 2}
                   and report["subject"]["identity"]["model"] == model
                   and report["provenance"]["sdkVersion"] == leg.sdk_version
                   and "real-daw" in report["unverified"])
    profiled = command("profile", "profile", model, "--seconds", "0.5", "--voices", "2", "--random-blocks")
    if profiled is not None and profiled.returncode == 0:
        profile = build / "profile" / model
        stats = json.loads((profile / "stats.json").read_text(encoding="utf-8"))
        leg.record(f"{label} render statistics", stats["model"] == model and stats["blocks"]["count"] > 0
                   and stats["peak"] > 0 and stats["nonFiniteSamples"] == 0
                   and stats["rtViolations"] == 0 and stats["allocations"] == 0
                   and stats["guardCompiledIn"] == (configuration == "Guarded"))
        rendered = command("render", "render", str(profile / "scenario.json"), "--out", str(profile / "replay.wav"))
        if rendered is not None and rendered.returncode == 0:
            leg.record(f"{label} render replay is identical",
                       (profile / "replay.wav").read_bytes() == (profile / "render.wav").read_bytes())
    if configuration == "Guarded":
        command("trace", "trace", model, "--seconds", "0.5", "--voices", "2")
    check_preview(leg, cli, source, build, name, configuration)


def check_preview(leg: Leg, cli: Path, source: Path, build: Path, name: str, configuration: str) -> None:
    """Run the documented, generated workflow rather than maintaining a parallel tutorial."""
    label = f"{name} {configuration} walkthrough"
    output = build / "walkthrough" / configuration
    command = [sys.executable, str(source / "preview.py"), "--keel", str(cli),
               "--build-dir", str(build), "--config", configuration, "--out", str(output)]
    if configuration == "Release":
        command.append("--package")
    result = leg.run(label, command, cwd=source, timeout=120)
    if result is None or result.returncode != 0:
        return
    stats = json.loads((output / "stats.json").read_text(encoding="utf-8"))
    scene = json.loads((output / "scenario.json").read_text(encoding="utf-8"))
    saved = json.loads((output / "state.json").read_text(encoding="utf-8"))
    evidence = json.loads((output / "validation/report.json").read_text(encoding="utf-8"))
    leg.record(f"{label} audible and clean", stats["peak"] > 0 and stats["nonFiniteSamples"] == 0
               and stats["rtViolations"] == 0 and stats["allocations"] == 0
               and stats["guardCompiledIn"] == (configuration == "Guarded")
               and evidence["status"] == "partial" and evidence["counts"] == {"pass": 1, "fail": 0, "skip": 2})
    leg.record(f"{label} automation saved by stable ID",
               all(saved["parameters"][lane["param"]] == lane["points"][-1][1] for lane in scene["automation"]))

    # Reopen the saved state in two new processes. Remove automation so it cannot hide lost values.
    scene.pop("automation", None)
    replay_scene = output / "saved-state-scenario.json"
    replay_scene.write_text(json.dumps(scene) + "\n", encoding="utf-8")
    for take in ("first", "second"):
        leg.run(f"{label} reopen {take}", [sys.executable, str(cli), "render", str(replay_scene),
                "--out", str(output / f"{take}.wav"), "--build-dir", str(build), "--config", configuration,
                "--", "--load-state", str(output / "state.json"), "--save-state", str(output / f"{take}.json")],
                cwd=source, timeout=120)
    first, second = output / "first.wav", output / "second.wav"
    leg.record(f"{label} state replay", first.is_file() and second.is_file() and first.read_bytes() == second.read_bytes()
               and json.loads((output / "first.json").read_text(encoding="utf-8"))["parameters"] == saved["parameters"]
               and json.loads((output / "second.json").read_text(encoding="utf-8"))["parameters"] == saved["parameters"])
    original = (output / "preview.wav").read_bytes()
    refused = leg.run(f"{label} preserves existing output", command, cwd=source, ok_codes=(1,), timeout=120)
    leg.record(f"{label} new-directory diagnostic", refused is not None and refused.returncode == 1
               and "NEW --out directory" in refused.stderr and (output / "preview.wav").read_bytes() == original)
    if configuration == "Release":
        archives = list((output / "package").glob("*.zip"))
        complete = False
        if len(archives) == 1:
            with zipfile.ZipFile(archives[0]) as archive:
                paths = archive.namelist()
                complete = any(p.endswith(".clap") for p in paths) and any(p.endswith(".exe") for p in paths) \
                    and any(p.endswith(".vst3/Contents/Resources/moduleinfo.json") for p in paths)
        leg.record(f"{label} package includes formats and app", complete)


def summary(leg: Leg) -> int:
    failed = leg.failed()
    skipped = [name for name, verdict in leg.results if verdict == "skip"]
    informational = [name for name, verdict in leg.results if verdict == "info" or verdict.startswith("note")]
    passed = len(leg.results) - len(failed) - len(skipped) - len(informational)
    # Every verdict stays on disk, so a count quoted anywhere can be re-derived from the run itself.
    record = {"passed": passed, "skipped": len(skipped), "informational": len(informational),
              "failed": len(failed), "sdkVersion": leg.sdk_version,
              "results": [{"name": name, "verdict": verdict} for name, verdict in leg.results]}
    (leg.staging / "results.json").write_text(json.dumps(record, indent=2) + "\n", encoding="utf-8")
    print()
    print(f"sdk_smoke: {passed} passed, {len(skipped)} skipped, {len(informational)} informational, "
          f"{len(failed)} failed; logs in {leg.logs}")
    for name in failed:
        print(f"  failed: {name}")
    for name in skipped:
        print(f"  skipped: {name}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
