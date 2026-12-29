# ADR-0001: C++20 baseline, toolchain minimums, no exceptions or RTTI

Status: Accepted (2026-09-03)

## Context

The framework must compile with the three mainstream compilers on Windows, macOS and Linux, run inside hosts built with arbitrary toolchains, and keep realtime paths free of hidden costs. Language choice also determines how much of the realtime-safety story the compiler can carry (R-RT-02) and how fast builds are (O-12).

## Options

- **A. C++20 baseline; no modules; exceptions and RTTI disabled.** Concepts, `constexpr` improvements, `std::span`, `std::bit_cast`, designated initialisers, `<bit>`, three-way comparison are all available on MSVC 19.40+, Clang 18+, Apple Clang 15+, GCC 13+.
- **B. C++23 baseline.** Adds `std::expected`, deducing `this`, `std::print`; Apple Clang and MSVC support is uneven in 2026, and `std::expected` alone does not justify excluding toolchains.
- **C. C++17 for maximum reach.** Loses concepts (needed for the `processor::Model` design) and `constexpr` power for descriptors.

## Decision

Option A. Minimum toolchains: MSVC 2022 17.10 (19.40), Clang 18 (clang-cl on Windows), Apple Clang 15, GCC 13. Clang 20+ is additionally required for the realtime static-analysis and RealtimeSanitizer CI legs (ADR-0003). C++23 features may be adopted individually behind feature-test macros once every minimum toolchain supports them; none are approved at the time of writing. C++20 modules are not used until CMake and all three compilers handle them without special-casing.

Exceptions and RTTI are disabled framework-wide (ADR-0015): throwing across a plugin ABI boundary is fatal, unwinding is not realtime-safe, and `dynamic_cast` is replaced by static capability ids.

## Consequences

- Third-party code compiled inside Keel must build without exceptions (all adopted dependencies do; the VST3 SDK interfaces and CLAP headers need none).
- Standard-library facilities that throw on error (e.g. `std::vector::at`) are avoided; `Result` carries errors.
- Objective-C++ is confined to `*.mm` files in `formats/au`, `devices/coreaudio`, `devices/midi` and `ui/platform`.

## Revisit when

Every minimum toolchain supports `std::expected`, deducing `this` and `std::format` completely (expected review: Q3 2027), or when a host platform mandates a newer standard.
