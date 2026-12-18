#!/usr/bin/env python3
"""Runs the VST3 SDK's validator on a bundle (docs/PLUGIN_FORMATS.md section 5).

Usage: validate_vst3.py <bundle.vst3> [--validator <path>] [-- <extra validator arguments>]

The validator is the command-line host from the VST3 SDK (public.sdk/samples/vst-hosting/validator,
MIT). It is a tool, not a dependency, so only the interface headers are vendored: this script uses
the executable named by KEEL_VST3_VALIDATOR, then --validator, then a `validator` on the PATH, then
the tool build under keel-tools\\vst3sdk\\build (every root tool_roots() names), and explains how to
build it when none is found, listing where it looked. Exit codes: 0 the validator ran and passed, 1 it
ran and failed (its own exit code is printed), 2 the bundle is missing, 3 no validator is available. A
validator's own exit code is never passed through, so 3 always means unavailable.
"""
import os
import pathlib
import shutil
import subprocess
import sys


def tool_roots() -> list[pathlib.Path]:
    """Every folder keel-tools can be in. The Claude desktop app keeps what it creates under
    %LOCALAPPDATA% in its package's private storage: a process inside the app finds keel-tools at
    %LOCALAPPDATA%\\keel-tools (and at the package path, which is the same file), a process outside it
    only at %LOCALAPPDATA%\\Packages\\Claude_<id>\\LocalCache\\Local\\keel-tools. This is NOT the explanation
    of the 2026-09-21 session that found no validator with both installed - inside the app the two
    spellings are one file (docs/PLUGIN_FORMATS.md section 3); that cause is unknown, which is why a
    failure now prints every path it tried. validate_clap.py has the same function."""
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        return []
    roots = [pathlib.Path(local, "keel-tools")]
    roots += sorted(pathlib.Path(local, "Packages").glob("Claude_*/LocalCache/Local/keel-tools"))
    return roots


def find_local_build() -> str | None:
    for tools in tool_roots():
        root = tools / "vst3sdk" / "build"
        if not root.is_dir():
            continue
        for candidate in root.rglob("validator*"):
            if candidate.is_file() and candidate.suffix.lower() in ("", ".exe") and candidate.stem == "validator":
                return str(candidate)
    return None


def find_validator(override: str | None = None) -> str | None:
    validator = override or os.environ.get("KEEL_VST3_VALIDATOR") or shutil.which("validator") or find_local_build()
    return validator if validator and pathlib.Path(validator).is_file() else None


def candidates_tried(override: str | None) -> list[str]:
    """Every place find_validator looks, each with what was found there: the line that answers "why
    no validator" from the output alone (asked for by the UnReal and Velocity Magnet sessions)."""
    def file_state(path: str) -> str:
        return "a file" if pathlib.Path(path).is_file() else "NOT a file"
    env = os.environ.get("KEEL_VST3_VALIDATOR")
    on_path = shutil.which("validator")
    lines = [
        f"--validator: {override} ({file_state(override)})" if override else "--validator: not given",
        f"KEEL_VST3_VALIDATOR: {env} ({file_state(env)})" if env else "KEEL_VST3_VALIDATOR: not set",
        f"PATH: {on_path}" if on_path else "PATH: no 'validator' on it",
        f"LOCALAPPDATA: {os.environ.get('LOCALAPPDATA')}" if os.environ.get("LOCALAPPDATA") else "LOCALAPPDATA: not set",
    ]
    for root in tool_roots():
        build = root / "vst3sdk" / "build"
        lines.append(f"{build}: {'exists, no validator under it' if build.is_dir() else 'does not exist'}")
    return lines


def main() -> int:
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    bundle = args[0]
    validator = os.environ.get("KEEL_VST3_VALIDATOR")
    extra: list[str] = []
    rest = args[1:]
    while rest:
        if rest[0] == "--validator" and len(rest) > 1:
            validator = rest[1]
            rest = rest[2:]
        elif rest[0] == "--":
            extra = rest[1:]
            break
        else:
            extra.append(rest[0])
            rest = rest[1:]
    if not os.path.exists(bundle):
        print(f"validate_vst3: bundle not found: {bundle}", file=sys.stderr)
        return 2
    override = validator
    validator = find_validator(validator)
    if validator is None:
        print("validate_vst3: no VST3 validator found.", file=sys.stderr)
        print("  Build it from the VST3 SDK (steinbergmedia/vst3sdk with its base, pluginterfaces, public.sdk and cmake", file=sys.stderr)
        print("  submodules at the vendored tag, MIT): cmake -S <sdk> -B <sdk>/build -DSMTG_ENABLE_VST3_PLUGIN_EXAMPLES=OFF", file=sys.stderr)
        print("  -DSMTG_ENABLE_VSTGUI_SUPPORT=OFF && cmake --build <sdk>/build --target validator, under", file=sys.stderr)
        print("  %LOCALAPPDATA%\\keel-tools\\vst3sdk, or set KEEL_VST3_VALIDATOR / pass --validator <path>.", file=sys.stderr)
        print("  Candidates in the order they are tried (the first one set or found is the only one used):", file=sys.stderr)
        for line in candidates_tried(override if override != os.environ.get("KEEL_VST3_VALIDATOR") else None):
            print("    " + line, file=sys.stderr)
        return 3
    command = [validator] + extra + [bundle]
    print("validate_vst3:", " ".join(command))
    completed = subprocess.run(command, check=False)
    if completed.returncode != 0:
        print(f"validate_vst3: the validator exited {completed.returncode}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
