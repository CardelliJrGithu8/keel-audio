#!/usr/bin/env python3
"""Verifies that every module's #include <keel/...> lines stay within its declared dependencies
and that the declared dependency graph is acyclic (docs/adr/0002-rings-and-dependency-rules.md).

Usage: check_layering.py --root <repo root> --manifest <build>/keel_modules.txt
The manifest is written by keel_finalize() in cmake/keel_module.cmake: one "module @ dir: dep dep" line
per module, the directory relative to the repository ("module: dep dep" still reads as keel/<module>).
Only include/ and src/ directories are checked; tests and benchmarks may use any module. A module in
which no source file is found fails the check: until 2026-09-16 the manifest named no directories, and
devices, formats/standalone and app were resolved to directories that do not exist and passed unread.

The same scan fails a raw __FILE__ in a module's sources (2026-10-06). It is a machine path in every artifact
built from them, a shipped Release one included, which docs/SDK.md forbids and MSVC cannot trim (ADR-0024):
base::Mutex's re-entry message passed __FILE__ in every configuration, and the SDK leg found the source tree's
path in every product's Release binaries. Contract checks name their file through KEEL_CONTRACT_FILE
(keel/base/assert.hpp), which is __FILE__ only in Debug and Guarded; the testing and bench modules are linked
into tests and benchmarks, never into a shipped artifact. Comments are not read.
"""

from __future__ import annotations

import argparse
import re
import sys
from pathlib import Path

INCLUDE_RE = re.compile(r'^\s*#\s*include\s*<keel/([A-Za-z0-9_]+(?:/[A-Za-z0-9_]+)?)/')
SOURCE_SUFFIXES = {".hpp", ".cpp", ".mm", ".h", ".inl"}
FILE_MACRO_RE = re.compile(r'\b__FILE__\b')
# Where __FILE__ may appear: the definition of KEEL_CONTRACT_FILE, and modules no shipped artifact links.
FILE_MACRO_ALLOWED_FILES = {"keel/base/include/keel/base/assert.hpp"}
FILE_MACRO_ALLOWED_MODULES = {"testing", "bench"}


def code_of(line: str) -> str:
    """The line without a // comment. A string literal holding // ends the code early, which can only hide a
    __FILE__ that follows it on the same line - no source here writes one."""
    return line.split("//", 1)[0]


def load_manifest(path: Path) -> tuple[dict[str, list[str]], dict[str, str]]:
    """Returns the dependency map and, for modules outside keel/, their directories."""
    modules: dict[str, list[str]] = {}
    directories: dict[str, str] = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line or ":" not in line:
            continue
        name, deps = line.split(":", 1)
        name = name.strip()
        if " @ " in name:
            name, directory = (part.strip() for part in name.split(" @ ", 1))
            directories[name] = directory
        modules[name] = [d for d in deps.split() if d]
    return modules, directories


def module_of_include(path_component: str, modules: dict[str, list[str]]) -> str:
    # Nested modules (ui/core) are named with a slash in the manifest; fall back to the first component.
    if path_component in modules:
        return path_component
    return path_component.split("/", 1)[0]


def find_cycle(modules: dict[str, list[str]]) -> list[str] | None:
    WHITE, GREY, BLACK = 0, 1, 2
    colour = {m: WHITE for m in modules}
    stack: list[str] = []

    def visit(node: str) -> list[str] | None:
        colour[node] = GREY
        stack.append(node)
        for dep in modules.get(node, []):
            if dep not in colour:
                continue
            if colour[dep] == GREY:
                return stack[stack.index(dep):] + [dep]
            if colour[dep] == WHITE:
                found = visit(dep)
                if found:
                    return found
        stack.pop()
        colour[node] = BLACK
        return None

    for module in modules:
        if colour[module] == WHITE:
            cycle = visit(module)
            if cycle:
                return cycle
    return None


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--manifest", required=True, type=Path)
    args = parser.parse_args()

    modules, directories = load_manifest(args.manifest)
    if not modules:
        print("check_layering: no modules in manifest", file=sys.stderr)
        return 1

    violations: list[str] = []
    for name, deps in modules.items():
        allowed = set(deps) | {name}
        module_dir = args.root / directories[name] if name in directories else args.root / "keel" / name
        scanned = 0
        for sub in ("include", "src"):
            for file in (module_dir / sub).rglob("*"):
                if file.suffix not in SOURCE_SUFFIXES or not file.is_file():
                    continue
                scanned += 1
                rel = file.relative_to(args.root)
                file_macro_allowed = name in FILE_MACRO_ALLOWED_MODULES or rel.as_posix() in FILE_MACRO_ALLOWED_FILES
                for number, line in enumerate(file.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                    if not file_macro_allowed and FILE_MACRO_RE.search(code_of(line)):
                        violations.append(f"{rel}:{number}: module '{name}' names __FILE__, a machine path in "
                                          "every build, a shipped one included (docs/SDK.md): use "
                                          "KEEL_CONTRACT_FILE")
                    match = INCLUDE_RE.match(line)
                    if not match:
                        continue
                    target = module_of_include(match.group(1), modules)
                    if target not in allowed:
                        violations.append(f"{rel}:{number}: module '{name}' includes '{target}' without declaring it")
        if scanned == 0:
            shown = (module_dir.relative_to(args.root) if module_dir.is_relative_to(args.root) else module_dir).as_posix()
            violations.append(f"module '{name}': no source files under {shown}/include or {shown}/src "
                              "(does the manifest name the right directory?)")

    # The format adapters other than the standalone one are linked into every product but are not layered
    # modules, so the manifest names none of them; their sources are read for __FILE__ alone.
    covered = {(args.root / directories[n] if n in directories else args.root / "keel" / n).resolve() for n in modules}
    adapter_files = 0
    for adapter in sorted((args.root / "formats").glob("*")):
        if not adapter.is_dir() or adapter.resolve() in covered:
            continue
        for sub in ("include", "src"):
            for file in (adapter / sub).rglob("*"):
                if file.suffix not in SOURCE_SUFFIXES or not file.is_file():
                    continue
                adapter_files += 1
                rel = file.relative_to(args.root)
                for number, line in enumerate(file.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                    if FILE_MACRO_RE.search(code_of(line)):
                        violations.append(f"{rel}:{number}: adapter '{adapter.name}' names __FILE__, a machine "
                                          "path in every build, a shipped one included (docs/SDK.md): use "
                                          "KEEL_CONTRACT_FILE")

    cycle = find_cycle(modules)
    if cycle:
        violations.append("dependency cycle: " + " -> ".join(cycle))

    if violations:
        print("check_layering: FAILED", file=sys.stderr)
        for violation in violations:
            print("  " + violation, file=sys.stderr)
        return 1

    print(f"check_layering: OK ({len(modules)} modules, and {adapter_files} format adapter files read for __FILE__)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
