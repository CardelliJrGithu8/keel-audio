# ADR-0013: CMake with presets, Ninja, vendored builds, reproducibility rules

Status: Accepted (2026-09-03)

## Context

R-BUILD-01: three compilers, three operating systems, universal binaries on macOS, reproducible builds, one project definition producing every bundle (R-FMT-02). The brief mandates CMake unless strong evidence favours another system.

## Options

- **A. CMake ≥ 3.28 with `CMakePresets.json`, Ninja (Multi-Config), vendored dependencies built from source, Keel CMake functions for modules, kernels and plugins.**
- **B. CMake plus a package manager (vcpkg/Conan).** Adds network and toolchain-state dependence to builds; not needed with a dozen vendored libraries.
- **C. Bazel or Meson.** Better hermeticity (Bazel) or simplicity (Meson), but weaker IDE, Apple bundle and SDK integration, and foreign to most audio developers.

## Decision

Option A.

- Presets: `win-msvc`, `win-clangcl`, `mac`, `linux-gcc`, `linux-clang`; configurations Debug, Guarded (optimised with assertions and the RT guard), RelWithDebInfo, Release; sanitizer presets (asan-ubsan, tsan, rtsan).
- Functions: `keel_add_module(name DEPENDS …)` (static library, PRIVATE dependency linkage, include root at repository level), `keel_add_simd_kernels(target SOURCES … TARGETS …)`, `keel_add_plugin(TARGET … FORMATS clap vst3 au standalone …)` producing bundle targets, resource embedding, signing and notarization hooks.
- Options: `KEEL_BUILD_TESTS`, `KEEL_BUILD_BENCHMARKS`, `KEEL_BUILD_EXAMPLES`, `KEEL_BUILD_UI`, `KEEL_FORMATS`, `KEEL_X86_BASELINE`, `KEEL_SIMD_TARGETS`, `KEEL_ASIO_SDK_DIR`, `KEEL_GRAPH_SAMPLE`.
- Reproducibility: pinned toolchains in CI images, `-ffile-prefix-map`/`/pathmap`, `SOURCE_DATE_EPOCH`, deterministic archive flags, no absolute paths in artifacts, vendored dependencies with checksums, no network during builds.
- Python 3.11+ drives generation, audits, benchmarks and packaging; never a runtime dependency.
- LTO in Release; warnings as errors in CI; exceptions and RTTI off (ADR-0001).

## Consequences

- Developers need only a compiler, CMake, Ninja and Python.
- Universal macOS binaries are produced by CMake architectures settings; per-architecture dispatch targets are compiled accordingly.
- Bundle rules for each format live in the adapter's CMake, keeping `keel_add_plugin` format-neutral at its interface.

## Revisit when

CMake module support or a hermetic build requirement (e.g. regulated distribution) changes the calculus, or presets prove insufficient for product-level customisation.
