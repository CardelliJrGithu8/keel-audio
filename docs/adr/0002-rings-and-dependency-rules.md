# ADR-0002: Dependency DAG in rings instead of a strict layer stack

Status: Accepted (2026-09-03)

## Context

The brief proposed eleven linearly ordered layers. A framework with twenty-plus modules needs dependency rules that are enforceable by the build, keep the realtime core free of UI and SDK concerns, and let optional engines be omitted without touching anything else (ARCHITECTURE.md §3).

## Options

- **A. Strict linear layers as proposed.** Simple to explain; encodes false dependencies (events above the engine, tooling as a layer, engines on top), and forces peers such as `events` and `dsp` into an artificial order.
- **B. Explicit dependency DAG grouped into rings.** Each module declares its dependencies; the build enforces acyclicity and declared edges; rings give orientation and a few global rules (UI never depends on DSP or engines; adapters never depend on each other).
- **C. Flat modules without rules.** Fastest to start; historically produces cycles and utility dumping grounds within months.

## Decision

Option B. Rings: Ground (`base`, `rt`, `simd`), Signal (`audio`, `events`, `state`, `dsp`), Control (`params`, `mod`, `graph`, `processor`, `render`), Engines (`voices`, `sampler`, `grains`, `spectral`, `conv`), Surface (`ui/*`), Edge (`formats/*`, `devices/*`, `app`), Shop (tools, tests, benchmarks, examples). Rules:

1. A module depends only on lower rings or on explicitly listed peers in its ring; no cycles.
2. Ring 2 peer edges are exactly `processor → params`, `mod → params`, `graph → params, processor`, `render → processor`. `graph::PlanModel` wraps a plan as a `processor::Model`, so `processor` and `render` never depend on `graph`; `params` owns the `ModulationInput` buffers that `mod` fills, so `params` never depends on `mod`.
3. `ui/*` never depends on processor instances, `graph` internals or engines; it uses `processor::ControlBridge` and `processor::Feeds`, may run `dsp` algorithms on the UI thread, and `ui/bind` may declare edges to the control-side facets `mod::MatrixSurface` and `graph::PatchSurface`.
4. `formats/*` and `devices/*` depend only on core modules (`base`, `rt`, `simd`, `audio`, `events`, `state`, `params`, `processor`, `render`) and never on `graph`, `mod`, engines, `ui` or each other; `formats/standalone → devices` is the single exception. The host-thread-pool worker source is the `rt::WorkerSource` interface, so adapters implement it without `graph`.
5. Engines never depend on `ui` or `formats`; `voices → mod` provides the shared `VoiceSlot`, and `sampler → voices` reuses its note allocator (listed 2026-09-14, with the experimental sampler).
6. Platform code lives inside the module that needs it; there is no platform layer.

Enforcement: `module.cmake` declares `DEPENDS`; `keel_add_module` links dependencies PRIVATE; `scripts/check_layering.py` parses includes and fails on undeclared or cyclic edges.

Amendment (2026-09-16): as built, `keel_add_module` links dependencies PUBLIC so that transitive headers compile, and `scripts/check_layering.py` is the guard (it fails on undeclared or cyclic includes and on a module it cannot read). The Ring 2 peer edges are `processor → params`, `mod → params`, `graph → params, processor`, `render → params, processor` and `presets → params, processor`; Signal also holds `audiofile` and `image`, Control holds `presets`. Two known exceptions are open decisions: `ui/bind`'s `Editor` holds a `processor::Instance` (rule 3), and `formats/clap`/`formats/vst3` include `presets` always and `ui` under `KEEL_HAS_UI` (rule 4), outside the layering check.

## Consequences

- Adding a dependency edge is a reviewed change to `module.cmake`, visible in diffs.
- Some convenience is lost: a module cannot reach "up" for a helper; helpers move down or are duplicated deliberately.
- Rings are documentation; the DAG is the contract, so rings can be renamed without code changes.

## Revisit when

A module needs an edge that violates rules 2–4; the answer is usually a new lower-ring module or a bridge interface, not a rule change.
