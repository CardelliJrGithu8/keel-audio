# ADR-0003: Five-layer realtime safety enforcement

Status: Accepted (2026-09-03)

## Context

R-RT-01…03 require realtime safety enforced by tooling on every platform, with compile-time verification on at least one toolchain. Clang 20+ provides function-effect analysis (`[[clang::nonblocking]]`, `-Wfunction-effects`) and RealtimeSanitizer (`-fsanitize=realtime`); MSVC and GCC provide nothing comparable. Tokens in the type system can constrain framework APIs but not raw language facilities.

## Options

- **A. Convention and code review.** The industry norm; fails in practice (W-01).
- **B. Type-level capability tokens only.** Prevents misuse of framework APIs; blind to `new`, `std::mutex`, `std::function` and third-party calls.
- **C. Five layers: tokens (L1), Clang function-effect analysis (L2), RealtimeSanitizer (L3), runtime RT guard compiled into guarded artifacts (L4), conformance tests and telemetry (L5).** Each layer catches what the previous cannot; MSVC developers still get L1, L4 and L5 locally and L2/L3 through CI.

## Decision

Option C, specified in REALTIME_SAFETY.md. Concretely:

- `rt::Realtime` and `rt::NonRealtime` are non-copyable tokens created only at thread entry points; allocating or blocking framework APIs take `NonRealtime&`.
- `KEEL_RT` expands to `[[clang::nonblocking]]` on Clang and to nothing elsewhere; realtime functions are `noexcept`; virtual realtime entry points carry the attribute on their function type so indirect calls verify.
- The Clang CI leg treats `-Wfunction-effects` as an error; Linux and macOS legs run tests under RealtimeSanitizer with Keel's blocking primitives marked `[[clang::blocking]]`.
- The Guarded configuration compiles `operator new/delete` replacements, wrapped synchronisation and I/O, and platform allocation hooks into every Keel artifact (not only host executables, because module-local operator definitions do not intercept calls inside plugin libraries on Windows and macOS).
- Every processor, DSP unit and node kind instantiates the RT conformance template.

Amendment (2026-09-16): as built, the non-realtime token is `base::NonRealtime`, declared in `base` and re-exported as `rt::NonRealtime`; framework APIs take it as `const base::NonRealtime&`. Conformance templates exist for `processor::Model`s, DSP units and graph node kinds (`tests/conformance/`, RS-9); the DSP-unit template calls a unit through `KEEL_RT` helpers, so L2 and L4 both see the unit's entry points.

## Consequences

- Extra parameter on non-realtime framework APIs; accepted for the safety it buys and the services the tokens carry (role, arena, log, telemetry).
- Thread-local storage is banned on realtime paths: the first access allocates for dynamically loaded images on macOS and glibc, and Clang diagnoses every TLS access in a nonblocking function. The token carries what TLS would have carried, and the guard detects realtime scope through a thread registration table keyed by OS thread id.
- The guard replaces every `operator new/delete` form, uses hidden visibility and symbolic binding on Linux (a plugin otherwise binds to the host's `operator new`), captures raw frames into a preallocated buffer, and relies on the Windows CRT allocation hook only when the debug CRT is linked.
- Clang becomes a mandatory CI compiler even for Windows-only developers; local MSVC work remains possible.
- Third-party code reached from realtime paths (system libraries) is verified only by L3/L4; the adapter layer keeps such calls out of process paths.
- Attribute availability and exact diagnostics must be verified on the minimum Clang version during M1; the design does not depend on any single diagnostic.

## Revisit when

MSVC or GCC ship a comparable effect analysis (then L2 extends to them), or RealtimeSanitizer gains Windows support (then L3 extends).
