# ADR-0025 — Build the offline host with the product

Status: accepted (SDK renderer follow-up, 2026-09-10)
Amends: ADR-0021 (tooling), ADR-0024 (installed SDK).

## Context

M49 let an external product build tests, benchmarks, plug-in bundles and an application from an
installed SDK. Its model registration had no consumer: `keel-render` included and linked four
in-tree examples explicitly, so the installed CLI could not validate, profile or trace that product.

## Decision

Use the existing `keel_register_render_model()` hook for examples as well as products. A shared
`keel_add_render_tool(<target>)` helper generates calls to all registered functions and compiles
Keel's renderer and reporting sources into the product's own executable. The SDK installs these
sources and the CLAP/VST3 validator launcher scripts. It does not install example products or
external validator executables.

Call the helper once after all registrations. Reject late registrations and duplicate renderer
declarations at configure time, so a product cannot silently disappear from the tool. With no
registrations, the three built-in diagnostic models remain available. Place the executable at
`<build>/tools/<Config>/keel-render` for both generator kinds and any caller subdirectory; the
installed CLI selects it with `--build-dir` or `KEEL_BUILD_DIR`.

The generated registration calls keep the static libraries reachable during Release LTO. Guarded
compiles the same allocation interposition used by Keel's other test executables into the tool.
Neither the model API nor realtime processing changes.

## Alternatives

- Shipping a prebuilt renderer would only know the models compiled into it. Loading arbitrary
  product libraries would add a new ABI and lifecycle contract solely for offline development.
- Installing the examples would increase the SDK surface while still requiring a way to register
  the consuming product.
- Duplicating renderer code in scaffold templates would let installed and in-tree validation drift.

## Verification

The SDK smoke leg builds an effect and an instrument from the installed CLI, without checkout
environment variables, and checks model isolation, parameter export, offline validation, nonzero
profiled audio, identical render replay and Guarded tracing. A separate single-config consumer
tests no registrations, a subdirectory caller and configure failures for wrong call ordering.
The install audit requires the new sources and launchers. See docs/SDK.md for measured results
and the distinction between passing Keel's offline checks and running external format validators.
