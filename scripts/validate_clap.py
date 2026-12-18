#!/usr/bin/env python3
"""Runs the external CLAP validator on a bundle (docs/PLUGIN_FORMATS.md section 3).

Usage: validate_clap.py <bundle.clap> [--validator <path>] [-- <extra validator arguments>]

The validator is free-audio's clap-validator (MIT). It is a tool, not a dependency, so it is not
vendored: this script uses the executable named by KEEL_CLAP_VALIDATOR, then --validator, then a
`clap-validator` on the PATH, then keel-tools\\clap-validator (every root tool_roots() names), and
explains how to obtain it when none is found, listing where it looked. Exit codes: 0 the validator
ran and passed, 1 it ran and failed (its own exit code is printed), 2 the bundle is missing, 3 no
validator is available. A validator's own exit code is never passed through, so 3 always means
unavailable.
"""
import os
import pathlib
import shutil
import subprocess
import sys


def tool_roots() -> list[pathlib.Path]:
    """Every folder keel-tools can be in: %LOCALAPPDATA%\\keel-tools for a process inside the Claude
    desktop app, and %LOCALAPPDATA%\\Packages\\Claude_<id>\\LocalCache\\Local\\keel-tools, where that
    folder physically is, for a process outside it. validate_vst3.py has the same function and says
    why both are searched."""
    local = os.environ.get("LOCALAPPDATA")
    if not local:
        return []
    roots = [pathlib.Path(local, "keel-tools")]
    roots += sorted(pathlib.Path(local, "Packages").glob("Claude_*/LocalCache/Local/keel-tools"))
    return roots


def find_validator(override: str | None = None) -> str | None:
    validator = override or os.environ.get("KEEL_CLAP_VALIDATOR") or shutil.which("clap-validator")
    if validator is None:
        for tools in tool_roots():
            root = tools / "clap-validator"
            if not root.is_dir():
                continue
            for candidate in root.rglob("clap-validator*"):
                if candidate.is_file() and candidate.suffix.lower() in ("", ".exe"):
                    validator = str(candidate)
                    break
            if validator is not None:
                break
    return validator if validator and pathlib.Path(validator).is_file() else None


def candidates_tried(override: str | None) -> list[str]:
    """Every place find_validator looks, each with what was found there (validate_vst3.py has the
    same function and says why)."""
    def file_state(path: str) -> str:
        return "a file" if pathlib.Path(path).is_file() else "NOT a file"
    env = os.environ.get("KEEL_CLAP_VALIDATOR")
    on_path = shutil.which("clap-validator")
    lines = [
        f"--validator: {override} ({file_state(override)})" if override else "--validator: not given",
        f"KEEL_CLAP_VALIDATOR: {env} ({file_state(env)})" if env else "KEEL_CLAP_VALIDATOR: not set",
        f"PATH: {on_path}" if on_path else "PATH: no 'clap-validator' on it",
        f"LOCALAPPDATA: {os.environ.get('LOCALAPPDATA')}" if os.environ.get("LOCALAPPDATA") else "LOCALAPPDATA: not set",
    ]
    for root in tool_roots():
        folder = root / "clap-validator"
        lines.append(f"{folder}: {'exists, no clap-validator in it' if folder.is_dir() else 'does not exist'}")
    return lines


def main() -> int:
    args = sys.argv[1:]
    if not args:
        print(__doc__)
        return 1
    bundle = args[0]
    validator = os.environ.get("KEEL_CLAP_VALIDATOR")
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
        print(f"validate_clap: bundle not found: {bundle}", file=sys.stderr)
        return 2
    override = validator
    validator = find_validator(validator)
    if validator is None:
        print("validate_clap: no CLAP validator found.", file=sys.stderr)
        print("  Install free-audio's clap-validator (https://github.com/free-audio/clap-validator, MIT) and either", file=sys.stderr)
        print("  put clap-validator on the PATH, set KEEL_CLAP_VALIDATOR to the executable, or pass --validator <path>.", file=sys.stderr)
        print("  Candidates in the order they are tried (the first one set or found is the only one used):", file=sys.stderr)
        for line in candidates_tried(override if override != os.environ.get("KEEL_CLAP_VALIDATOR") else None):
            print("    " + line, file=sys.stderr)
        return 3
    if os.name == "nt" and not os.environ.get("KEEL_CLAP_VALIDATOR_ALL"):
        # clap-validator 0.4.1 demands file locations with a leading slash ("/C:/...") and then opens
        # them unconverted, which Windows rejects (error 123); its crawl and load tests can therefore
        # never pass here (docs/PRESETS.md section 3). The adapter's fake-host test covers the provider.
        print("validate_clap: excluding preset-discovery-crawl and preset-discovery-load on Windows (clap-validator cannot open"
              " leading-slash locations; KEEL_CLAP_VALIDATOR_ALL=1 runs them anyway)")
        extra = ["-x", "preset-discovery-crawl", "-x", "preset-discovery-load"] + extra
    command = [validator, "validate", bundle] + extra
    print("validate_clap:", " ".join(command))
    completed = subprocess.run(command, check=False)
    if completed.returncode != 0:
        print(f"validate_clap: clap-validator exited {completed.returncode}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
