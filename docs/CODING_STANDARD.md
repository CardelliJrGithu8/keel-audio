# Keel — Coding Standard

Status: baseline (2026-09-03). Applies from the first line of M1. The committed clang-format configuration is authoritative for layout; this document covers what tools cannot decide.

## 1. Language and compilation

- C++20 is the baseline (ADR-0001). C++23 features are used only when every baseline toolchain supports them and a feature-test macro guards the use; none are approved yet.
- No C++20 modules; headers only.
- Exceptions and RTTI are disabled framework-wide (`-fno-exceptions -fno-rtti`; MSVC `/EHs-c- /GR- /D_HAS_EXCEPTIONS=0`). Errors travel as `Result<T, Error>` (ADR-0015).
- `-fno-math-errno`; floating-point contraction disabled (`-ffp-contract=off`, MSVC `/fp:precise` with contraction off). Fused multiply-add is always explicit through `simd::fma` or `std::fma`, so scalar reference paths are deterministic across compilers.
- `-ffast-math` and `/fp:fast` are forbidden globally; a kernel may opt in to specific relaxations with a comment stating the numerical argument.
- Warnings are errors in CI. Baseline sets: MSVC `/W4 /permissive- /Zc:__cplusplus /Zc:preprocessor`; Clang/GCC `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Wnon-virtual-dtor -Wold-style-cast -Wcast-align -Wunused -Woverloaded-virtual -Wnull-dereference -Wdouble-promotion -Wimplicit-fallthrough`; Clang 20+ adds `-Wfunction-effects -Wperf-constraint-implies-noexcept` (clang-cl too: clang-cl 22.1.8's `/W4` includes neither).

## 2. Naming

| Entity | Style | Example |
|---|---|---|
| Namespaces | lower, one per module | `keel::rt`, `keel::dsp` |
| Types, concepts, template parameters | PascalCase | `SpscQueue`, `Model`, `SampleType` |
| Functions, methods, variables, parameters | camelCase | `pushBlock`, `numFrames` |
| Private and protected data members | camelCase with trailing underscore | `frames_` |
| Constants and constexpr values | `k` prefix + PascalCase | `kMaxFrames` |
| Enumerations | `enum class` with a fixed underlying type; PascalCase enumerators | `enum class Kind : uint8_t { AudioIn, AudioOut }` |
| Macros | `KEEL_` + UPPER_SNAKE | `KEEL_RT`, `KEEL_ASSERT` |
| Files | snake_case; `.hpp`/`.cpp`; `.mm` for Objective-C++ | `spsc_queue.hpp`, `metal_backend.mm` |
| Tests and benchmarks | `<subject>_test.cpp`, `<subject>_bench.cpp` | `spsc_queue_test.cpp` |

Names describe the concept, not the implementation, and never copy the naming of another framework's public API.

The Surface ring is the one exception to "one namespace per module": the modules a product author touches directly (`ui/paint`, `ui/core`, `ui/widgets`, `ui/bind`) share `keel::ui`, so that `ui::Painter`, `ui::Rect` and `ui::Knob` read naturally; backends nest (`keel::ui::gpu`, `keel::ui::text`, `keel::ui::platform`).

## 3. Files and headers

- One primary type per header; headers stay under roughly 400 lines; a module never has a single giant header.
- `#pragma once`. Include order: the matching header, `<keel/…>` headers, third-party headers (`SYSTEM`), standard headers, platform headers. Angle brackets for all includes.
- Public headers under `keel/<module>/include/keel/<module>/`; implementation under `src/`; platform-specific code under `src/<platform>/`.
- Implementation details go in `keel::<module>::detail`. Nothing in `detail` is documented for users.
- No public header includes a third-party header; wrappers hide them (DEPENDENCIES.md §1.3).
- Every class comment states its thread role: `Threads: Control only`, `Threads: Realtime (process), Control (configure)`.

## 4. Ownership and memory

- Rule of zero. `std::unique_ptr` for ownership in non-realtime code; raw pointers and references are non-owning; `std::span` for ranges.
- `std::shared_ptr` is limited to tools and tests. Shared immutable realtime data uses `rt::SharedRef<T>`.
- Realtime allocation rules are in REALTIME_SAFETY.md and are not restated here; `KEEL_RT` functions are `noexcept`, the attribute is repeated on out-of-line definitions, and inline templates are left unannotated so that Clang verifies them by inference per instantiation (RS-7).
- No `thread_local` anywhere in code reachable from realtime paths (RS-2); per-thread state travels in the `rt::Realtime` token or the thread registration table.
- Containers in realtime paths: `FixedVector`, `BoundedVector`, `std::array`, `std::span` only.

## 5. Errors and contracts

- `[[nodiscard]]` on every function returning `Result`, `Status`, a pointer or a bool that signals success.
- `KEEL_EXPECT(cond)`: precondition check, realtime-safe, active in Debug and Guarded builds. `KEEL_ASSERT(cond)`: internal invariant, same activation. `KEEL_VERIFY(cond)`: always active, non-realtime only, terminates through the assert handler (the test macro family is `KEEL_CHECK`/`KEEL_REQUIRE`, hence the distinct name). Each names its file through `KEEL_CONTRACT_FILE`, `__FILE__` in Debug and Guarded and no path in a shipped build (docs/SDK.md); a check written by hand does the same, and a raw `__FILE__` in a module's sources fails `scripts/check_layering.py`.
- A failed check calls the installed handler; the default prints and aborts, and tests may install a recording handler that returns. Code after a failed `KEEL_EXPECT` therefore continues on a bounded path (returns nullptr or false, clamps, ignores) so that a returning handler never leads to memory unsafety.
- Never assert on untrusted data; validate and return an error.

## 6. Types and templates

- Prefer `constexpr` tables and `consteval` validation for descriptors (parameters, ports, layouts).
- Concepts over SFINAE; public templates carry a concept constraint.
- Avoid deep metaprogramming in public API; keep template instantiation depth and compile time in mind (measure with `-ftime-trace` when a header becomes heavy).
- Fixed-width integers from `<cstdint>`; `size_t` only for byte sizes and container sizes; frame counts are `uint32_t`.
- Sample type is a template parameter `T` constrained to `float` or `double` in `audio` and `dsp` (ADR-0005).

## 7. Concurrency

- Only `rt` primitives cross thread roles. Any new primitive is an ADR.
- Every atomic carries a comment naming the writer and reader roles and the memory-order argument.
- No `volatile` for synchronisation. No double-checked locking.

## 8. DSP style

- Unit shape: `prepare(const base::NonRealtime&, const Config&)`, `reset()` (`KEEL_RT`), `process(...)` (`KEEL_RT`); state is explicit members; no hidden re-initialisation inside `process`.
- Each unit documents latency, tail, supported sample types, block-partition independence and numerical tolerance.
- SIMD only through `simd::Vec`; raw intrinsics live inside `simd` alone.
- A kernel lands with a scalar reference implementation, an equivalence test and a benchmark entry.
- Randomness through `dsp::Rng` (seeded, counter-based); never `rand()` or `std::random_device` in processing code.

## 9. Tests and benchmarks

- Every module has `tests/` and, for realtime code, `bench/`. A pull request that adds a `processor::Model` without an instantiation of the processor conformance template (`tests/conformance/processor/processor_conformance.hpp`) is incomplete, and so is one that adds a `dsp` unit without an instantiation of the DSP-unit template (`tests/conformance/dsp/dsp_unit_conformance.hpp`) or a graph node kind without one of the node template (`tests/conformance/graph/node_conformance.hpp`); RS-9 lists the checks.
- Golden files are compared with a `render::Tolerance` argument; changing a golden file requires an explanation in the commit message.
- Benchmarks register through the `keel::bench` harness and produce JSON; numbers in documentation cite the baseline file they came from.

## 10. Documentation

- `///` comments on public API: purpose, thread role, realtime status, complexity where non-obvious, overflow behaviour for anything with capacity.
- Decisions with alternatives are ADRs (`docs/adr/NNNN-title.md`) using Context / Options / Decision / Consequences / Revisit-when.
- `STATE.md` is updated in the same change that alters module status, test status or benchmark baselines.

## 11. Prohibited

`using namespace` in headers; global mutable state (registries are initialised at load and immutable afterwards); `static` locals with dynamic initialisers in realtime code; `dynamic_cast`, `typeid`, exceptions; `std::function` in realtime paths; `goto`; macros for anything a `constexpr` function can express; commented-out code; TODOs without an issue reference; copying code from any other framework or tutorial.

## 12. Formatting

clang-format with the committed configuration (4-space indentation, 110-column limit, attached braces, pointer alignment left, includes sorted by the groups in §3). Do not hand-format. clang-tidy has no committed configuration and does not run in CI yet.

## 13. Change hygiene

- Commit subjects are `<module>: <imperative summary>`; bodies explain why.
- A change is complete when it builds on all presets, tests pass in Guarded, benchmarks are recorded when relevant and documentation is updated.
- No rewrites of working subsystems for taste; a rewrite needs a benchmark or a defect as its reason and an ADR if it changes a decision.
- A stable API that changes keeps its old form for one release, marked `KEEL_DEPRECATED("what to use instead")` and never with a bare `[[deprecated]]`, so products that build with warnings as errors keep compiling (docs/SDK.md §5). Migrate every in-tree caller in the same change, since Keel's own build treats a deprecated call as an error, and add it to the SDK leg's deprecated-forms probe (`scripts/fixtures/deprecated_forms_sdk_probe.cpp`).
