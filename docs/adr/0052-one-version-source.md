# ADR-0052 — Keel's version is declared once, in the header the binaries compile

Status: accepted (2026-09-17).
Amends: ADR-0024 (the installed SDK).

## Context

Keel declared its version twice. `keel/base/platform.hpp` defined `KEEL_VERSION_MAJOR`, `MINOR` and
`PATCH`, and the root `CMakeLists.txt` declared `project(keel VERSION 0.1.0)`. Nothing compared them,
and four consumers read one or the other:

| Consumer | Read | Effect of a wrong number |
|---|---|---|
| `keel::presets` (`library.cpp`) | the macros | `frameworkVersion` stamped into **every preset a user saves**, permanently |
| `tools/render/report.cpp` | the macros | the version printed in a render report |
| `KeelConfigVersion.cmake`, `share/keel/VERSION` | `project()` | which SDKs a product's `find_package` accepts |
| `keel new`, `scripts/sbom.py` | `project()` | the version every scaffolded product pins; the bill of materials |

Measured on 2026-09-17: changing `project()` alone to `0.2.0` and configuring produced an SDK package
and a `VERSION` file saying `0.2.0`, a `keel new` scaffolding `find_package(Keel 0.2)`, and compiled
binaries still saying `0.1.0` — with no error, no warning and no failing test. The reverse edit is
worse and quieter: presets would record a version the SDK never published.

This is the mechanism under docs/SDK.md's compatibility promises. A two-version SDK upgrade exercise
(M63-A2) cannot mean anything while bumping the version is a two-place manual edit nothing checks.

## Options

- **A:** Generate the version header from CMake (`configure_file`), making `CMakeLists.txt` the source.
  Conventional, and how the owner's earlier framework did it (`SUBSTRATE_VERSION_*` compile
  definitions). Rejected here for two reasons. Compile definitions cannot work at all: the SDK installs
  headers that an external product compiles without Keel's definitions, so `KEEL_VERSION_*` would be
  invisible or, worse, differ between translation units. A generated *header* would work, but it puts a
  public stable header in the build tree, which the SDK audit's "every include in every installed header
  resolves inside the SDK" rule and the compile-every-header-alone check both have to be taught about —
  real plumbing for no gain over C.
- **B:** Keep both declarations and add a configure-time check that they agree. Cheapest to write.
  Rejected: it leaves two places to edit at every release and only promises to complain when someone
  edits one. The duplicate is the defect; a check is a guard on a defect kept deliberately.
- **C (chosen):** The header is the source, and `CMakeLists.txt` parses it before `project()`.

## Decision

`keel/base/platform.hpp` declares the version. **Releasing a new version means editing those three
macros and nothing else.** The root `CMakeLists.txt` parses them with `file(STRINGS)` before
`project()`; the CMake package version, `share/keel/VERSION`, the bill of materials and the
`find_package(Keel <major.minor>)` that `keel new` writes are all derived from that.

The header is the source rather than the build because it is the artifact that carries the number
where it cannot be corrected: compiled into every binary, and stamped into every preset a user saves.
A number that disagrees with the header is wrong about what is actually on disk.

Each macro must be on one line, defined exactly once, as a plain integer with nothing after it, not
even a comment. The configure fails by name — naming the file, the macro and the required form — if
that stops being true, rather than defaulting to anything.

## Consequences

- One edit site. `scripts/sbom.py` and `keel new`'s checkout path read the header too; `sbom.py` no
  longer falls back to `0.0.0` when it cannot find a version, because a bill of materials that quietly
  says `0.0.0` is the kind of untrue document this repository does not keep — it now fails.
- A cost worth naming: the version now lives in a C++ header rather than in the build system, which is
  not where a release engineer looks first. docs/SDK.md, the header itself and the root
  `CMakeLists.txt` each say so at the point of use.
- Verified, not asserted:
  - `version_test.cpp` (in `keel_base_tests`) checks that CMake's parse and the macros agree — the one
    way the single source can come apart unnoticed, since nothing in C++ can see the parse.
  - `scripts/sdk_audit_test.py` covers `version_records()`: an installed prefix whose
    `share/keel/VERSION`, `KEEL_VERSION_*` macros and CMake package version disagree is a prefix two
    releases wrote over each other. docs/SDK.md already forbade a product to mix libraries from two
    releases; nothing had enforced it. Now `keel_check_install` does, in every leg.
  - `test_cli.py` asserts the scaffolded `find_package(Keel <major.minor>)` against the version read
    from the header, not against what `cmd_new` thinks — which would only prove it agrees with itself.
- The defect this ADR describes was found while preparing M63-A2, and closing it is that milestone's
  first prerequisite. The upgrade exercise itself remains to do.
