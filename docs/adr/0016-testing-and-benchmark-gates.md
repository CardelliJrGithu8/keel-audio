# ADR-0016: Conformance, golden, fuzz and benchmark gates in CI

Status: Accepted (2026-09-03)

## Context

R-TEST-01, R-PERF-03, P10: testing is mandatory; no performance claim without a benchmark; realtime and offline output must match; untrusted input is fuzzed.

## Options

- **A. Tests at each author's discretion; benchmarks ad hoc.** The usual outcome is W-10 and W-17.
- **B. Mandatory gates: unit tests per module; conformance templates for processors, DSP units and node kinds; golden renders with tolerance policies; fuzz targets for every parser; in-house benchmark harness with JSON baselines and regression comparison in CI; sanitizer and guarded legs.**
- **C. Property-based testing as the primary strategy.** Valuable for DSP invariants but insufficient for host-compatibility and performance.

## Decision

Option B, with property tests used inside conformance templates where invariants exist (partition independence, reset idempotence, linearity of linear units, energy bounds). Tooling: Catch2 v3 for tests; in-house `keel::bench` harness (warm-up, iteration control, cycle counter, percentiles, ns/sample, realtime-budget percentage, allocation counts, JSON output) with `scripts/bench_compare.py` gating >5 % regressions against committed baselines per platform class; libFuzzer targets under `tests/fuzz`; external validators via `keel validate`. Golden files carry sidecar tolerance policies (bit-exact where deterministic, ULP or dB bounds otherwise) and require a justification to change.

## Consequences

- Every realtime unit ships with tests, a conformance instantiation and a benchmark; pull requests without them are incomplete.
- Benchmark runners need stable hardware classes; noisy shared runners only produce advisory numbers.
- Google Benchmark is not used; the harness is small and audio-specific.
- The fuzz targets arrived in M25 under `tests/fuzz` with seed corpora and `keel fuzz`, and the Windows AddressSanitizer leg runs every suite; the ThreadSanitizer, UBSan and RealtimeSanitizer legs wait for the Linux and macOS machines.
- Amendment (2026-09-16): tests use the in-house `keel/testing` harness; Catch2 v3 remains for the suites ported from Substrate. `scripts/bench_compare.py` runs through `keel bench --compare` on a quiet local machine; no CI leg runs benchmarks (the repository has no remote, so CI has never run).

## Revisit when

Baseline drift across hardware classes makes the 5 % gate noisy (then per-class thresholds and statistical tests are introduced).
