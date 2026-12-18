#!/usr/bin/env python3
"""Audits multi-target SIMD object files for one-definition-rule hazards (docs/adr/0004).

Every symbol that Keel defines in a per-target object must live in a namespace named after the
target (baseline, avx2, ...), so that the same source compiled for two targets never produces two
definitions with the same mangled name. Symbols from the standard library or third parties are
expected to be duplicated and identical (the kernels are compiled without architecture flags), so
only symbols mentioning "keel" are checked.

Usage: odr_audit.py --build-dir <dir> [--config Guarded] [--allow-single-target]
Looks for object files under directories named *_simd_<target>.dir and uses dumpbin (MSVC) or nm.

An audit that looked at nothing has not passed. Exit 2, not 0, when fewer than two targets are found
(a wrong --build-dir, a --config no directory is named after, a tree nobody built), when a symbol dump
fails, and when no Keel symbol was read at all; until 2026-11-11 each of those printed a line and
returned 0. A build with one target on purpose (KEEL_X86_BASELINE=v3) says so with
--allow-single-target.
"""

from __future__ import annotations

import argparse
import os
import re
import shutil
import subprocess
import sys
from collections import defaultdict
from pathlib import Path

TARGET_NAMES = ("baseline", "avx2", "avx512", "neon")


def find_objects(build_dir: Path, config: str | None) -> dict[str, list[Path]]:
    objects: dict[str, list[Path]] = defaultdict(list)
    for root, _dirs, files in os.walk(build_dir):
        root_path = Path(root)
        match = re.search(r"_simd_(\w+)\.dir", str(root_path))
        if not match:
            continue
        target = match.group(1)
        if config and config not in root_path.parts:
            continue
        for file in files:
            if file.endswith((".obj", ".o")):
                objects[target].append(root_path / file)
    return objects


class DumpFailed(Exception):
    """A symbol dump that did not run to the end: its object file was not audited."""


def run_dump(command: list[str], obj: Path) -> str:
    done = subprocess.run(command, capture_output=True, text=True, check=False)
    if done.returncode != 0:
        detail = (done.stderr or done.stdout or "").strip().splitlines()
        raise DumpFailed(f"{command[0]} returned {done.returncode} for {obj}" + (f": {detail[-1]}" if detail else ""))
    return done.stdout


def defined_symbols(obj: Path, dumpbin: str | None, nm: str | None) -> set[str]:
    symbols: set[str] = set()
    if dumpbin:
        out = run_dump([dumpbin, "/symbols", str(obj)], obj)
        for line in out.splitlines():
            # e.g. "00A 00000000 SECT3  notype ()    External     | ?fill@avx2@detail@audio@keel@@... (void __cdecl ...)"
            if "External" not in line or "UNDEF" in line:
                continue
            parts = line.split("|", 1)
            if len(parts) == 2:
                symbols.add(parts[1].strip())
    elif nm:
        out = run_dump([nm, "--defined-only", "-C", str(obj)], obj)
        for line in out.splitlines():
            fields = line.split(maxsplit=2)
            if len(fields) == 3 and fields[1] in "TtWwVvDdBbRr":
                symbols.add(fields[2])
    return symbols


def is_target_scoped(symbol: str) -> bool:
    return any(f"::{name}::" in symbol or f"@{name}@" in symbol for name in TARGET_NAMES)


# Harness code included by per-target test units is compiled without architecture flags and is
# therefore identical in every unit; it is not kernel code and is exempt from the audit.
EXEMPT_NAMESPACES = ("keel::testing::", "keel::bench::", "@testing@keel@", "@bench@keel@")


def is_exempt(symbol: str) -> bool:
    return any(marker in symbol for marker in EXEMPT_NAMESPACES)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build-dir", required=True, type=Path)
    parser.add_argument("--config", default=None)
    parser.add_argument("--allow-single-target", action="store_true",
                        help="a build with one SIMD target on purpose: nothing to compare is then a pass")
    args = parser.parse_args()

    dumpbin = shutil.which("dumpbin")
    nm = shutil.which("nm") if not dumpbin else None
    if not dumpbin and not nm:
        print("odr_audit: neither dumpbin nor nm is available", file=sys.stderr)
        return 2

    objects = find_objects(args.build_dir, args.config)
    if len(objects) < 2:
        if args.allow_single_target and len(objects) == 1:
            print(f"odr_audit: one target ({next(iter(objects))}), as allowed; nothing to compare")
            return 0
        where = f"{args.build_dir}" + (f" (config {args.config})" if args.config else "")
        print(f"odr_audit: NOT RUN - {len(objects)} target(s) found under {where}; an audit needs two. "
              "Check --build-dir and --config, or pass --allow-single-target for a one-target build.", file=sys.stderr)
        return 2

    per_target: dict[str, set[str]] = {}
    try:
        for target, files in objects.items():
            collected: set[str] = set()
            for file in files:
                collected |= {s for s in defined_symbols(file, dumpbin, nm) if "keel" in s}
            per_target[target] = collected
    except DumpFailed as failure:
        print(f"odr_audit: NOT RUN - {failure}", file=sys.stderr)
        return 2
    empty = sorted(target for target, found in per_target.items() if not found)
    if empty:
        print(f"odr_audit: NOT RUN - no Keel symbol read from the objects of: {', '.join(empty)}", file=sys.stderr)
        return 2

    targets = sorted(per_target)
    hazards: set[str] = set()
    for i, first in enumerate(targets):
        for second in targets[i + 1:]:
            for symbol in per_target[first] & per_target[second]:
                if not is_target_scoped(symbol) and not is_exempt(symbol):
                    hazards.add(symbol)

    if hazards:
        print("odr_audit: FAILED - Keel symbols defined identically in more than one target:", file=sys.stderr)
        for symbol in sorted(hazards)[:50]:
            print("  " + symbol, file=sys.stderr)
        return 1
    print(f"odr_audit: OK ({', '.join(targets)}; {sum(len(v) for v in per_target.values())} Keel symbols checked)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
