# ADR-0012: Dependency policy — default no, permissive only, isolated, vendored

Status: Accepted (2026-09-03)

## Context

The framework must be fully owned (O-11), buildable offline and reproducibly (R-BUILD-01), and free of copyleft or fee-bearing terms in shipped products. Every dependency must be replaceable without touching more than its host module.

## Options

- **A. Liberal use of libraries wherever they save time.** Fast start; licensing and coupling debt; public API shaped by foreign types.
- **B. Strict policy: default no; licence allow-list; one module per dependency behind a Keel interface; vendored and pinned with manifests; built from source by our CMake; fuzzed at untrusted boundaries; tools recorded separately.**
- **C. Zero dependencies.** Writing a text shaper, font rasteriser and JSON parser is not a good use of the first year.

## Decision

Option B, specified in DEPENDENCIES.md. Adopted at baseline: CLAP headers (MIT), VST3 SDK 3.8+ (MIT), platform SDKs, FreeType, HarfBuzz, Catch2 (tests only), yyjson, stb_image, an OFL font. Optional and non-redistributable: ASIO SDK under Steinberg's proprietary agreement, located by a CMake variable. Rejected: Boost, Qt, immediate-mode toolkits, FFTW, libsamplerate, fmt, nlohmann/json, Google Benchmark, any third-party wrapper library in shipped code. Candidates with decision points: Skia (M6 gate), FFT backends (M3/M12), zstd, libFLAC, AccessKit, crash reporting.

## Consequences

- Some code (FFT, resampling, benchmark harness, JSON document model) is written in-house by choice; each has a bounded scope and a benchmark reference.
- Upgrading a dependency is a scripted, reviewed change with a manifest diff.
- The public repository question does not affect the policy (all vendored code is redistributable except ASIO, which is not vendored).

## Revisit when

A dependency's licence changes, a candidate's decision point arrives, or a rejected library gains a capability that would otherwise cost more than a month to build.
