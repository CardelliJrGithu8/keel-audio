# ADR-0015: Result-based error handling, no exceptions, no RTTI

Status: Accepted (2026-09-03)

## Context

Plugins run inside host processes built with unknown toolchains; exceptions crossing a C ABI are undefined; unwinding allocates and locks; RTTI-based casts are unbounded. Non-realtime code still needs rich errors for tools and UI.

## Options

- **A. Exceptions in non-realtime code, codes in realtime code.** Two idioms, and a single missed `noexcept` at an adapter boundary is fatal.
- **B. No exceptions anywhere; `Result<T, Error>` and `Status` with error codes, an optional non-realtime message, and source location in debug builds; `[[nodiscard]]` throughout.**
- **C. Integer error codes only.** Loses composition and context.

## Decision

Option B. `base::Error` carries a domain, a code, and (non-realtime only) a bounded message; `Result<T, Error>` is a small in-house type (aliased to `std::expected` when all minimum toolchains provide it). Realtime paths return codes or `Status` only. Assertions: `KEEL_EXPECT` (preconditions), `KEEL_ASSERT` (invariants) in Debug and Guarded builds; `KEEL_CHECK` always-on for non-realtime validation of untrusted data returning errors rather than terminating. Capability queries use static type ids rather than RTTI.

## Consequences

- Standard-library functions that report errors by throwing are not used; wrappers return `Result`.
- Third-party code is compiled with exceptions disabled where it supports it; otherwise it is called only from non-realtime code through a boundary that cannot leak.
- Error domains are catalogued per module for tools and localisation.

## Revisit when

A dependency that cannot build without exceptions becomes essential (then a per-module exception boundary is designed, never a framework-wide change).
