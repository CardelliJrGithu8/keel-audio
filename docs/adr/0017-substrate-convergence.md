# ADR-0017: Convergence with the existing Substrate code base

Status: Accepted (2026-09-03; the owner answered "go ahead and continue"; the repository lives in the Audio Framework folder)

## Context

An earlier framework by the same owner exists at `Claude Projects/Music software company` (codename Substrate): about 46 600 lines of C++20, 640 CTest tests passing on MSVC, with a tick-accurate core (segment iteration that never crosses a control-period boundary, with a written cut-invariance guarantee), lock-free primitives (SPSC queue, triple buffer, an epoch-parity exchange with its memory-order proof in the header), a hardened state module (typed tree, JSON and binary codecs written for hostile input, migrations, presets), a parameter module (frozen FNV-1a ids, six total mappings, a runtime set with tick-accurate automation), well-tested DSP utilities (fast math with measured bounds, counter-based random derivation, interpolation policies, windows, smoothers, ADSR, TPT filters, delay line, voice allocator), a granular engine phase (SoA grain pool, absolute-phase deterministic scheduler, renderer with partition accumulators summed in fixed order), a scenario-driven offline host with WAV I/O and block plans, an allocation guard with live-byte measurement, an include-boundary checker and a twelve-document architecture with a decision log (D-001…D-032).

Its design principles coincide with Keel's (roles not threads, allocate in prepare, absolute timing, derived randomness, enforced downward dependencies, views in hot paths, versioned state, permissive licences only). Its gaps are exactly the points Keel's reviews settled: realtime-scope detection through thread-local storage (forbidden by RS-2 for plugin bundles), no capability tokens, sparse nonblocking annotation and no Clang verification, no benchmarks, an unused scalar SIMD façade, a normalised-domain parameter value with no host modulation, per-note lanes or edit generations (ADR-0007), a processor contract without activation, flush, negotiation or state contexts, an event model without MIDI/UMP/output, no channel layouts, JUCE planned as the first adapter, and no macOS/Linux/GCC/Clang verification.

Keel at M1 has a verified Ring 0 (base, rt, testing) on MSVC and clang-cl with the stricter realtime model, and the reviewed architecture for everything above it. Re-implementing Substrate's Ring 1–3 material would repeat months of tested work.

## Options

- **A. Keel absorbs Substrate.** The Keel repository stays the home and the design of record; Substrate is imported with its history under `legacy/substrate/` and ported module by module into the rings (files moved with history, tests kept green at every step), adapting each to Keel's conventions (namespace, tokens, `KEEL_RT`, channel layouts, ADR-0007 value model). `legacy/` is deleted when empty.
- **B. Substrate absorbs Keel.** Substrate stays the code base and naming; Keel's documents, ADRs and Ring 0 improvements are applied to it incrementally.
- **C. Keep both.** Two frameworks, no reuse.

## Decision (recommended)

Option A. Reasons: Keel's Ring 0 already implements the stricter realtime model that Substrate's core would have to be rewritten to meet; Keel's ring structure and adapter plan (CLAP first, no JUCE) are the reviewed target; porting preserves Substrate's tested modules and history while retiring only the parts Keel supersedes (realtime scope, processor contract, serial work pool stub, scalar SIMD façade, skeleton modules). Port order, chosen so that every step lands with its tests: `util` → `dsp`; `state` → `state`; `param` → `params` (restructured per ADR-0007); `core` tick iteration, events and process context → `processor`/`events`; offline host → `render` and `tools`; processor invariants → `tests/conformance`; `granular` → `grains` (SIMD batching afterwards); documents D-001…D-032 → ADR references where they add information.

Substrate's original repository remains untouched as the historical record until the owner decides otherwise.

Port procedure (first applied to `util` → `dsp`, 2026-09-03): `scripts/port_substrate.py <module>` copies the listed headers, sources and Catch2 suites and applies the mechanical rewrites (namespaces, includes, `SB_ASSERT`/`SB_RT_ASSERT`/`SB_NONBLOCKING` → `KEEL_ASSERT`/`KEEL_EXPECT`/`KEEL_RT`, `core::Result`/`ErrorCode` → `base::Result`/`BaseError`, `RealtimeScope` → `testing::RealtimeProbe`, the rtcheck guard → `base::guard`, Substrate's flush-to-zero scope → `rt::DenormalGuard`); it lists every line it could not rewrite, which is finished by hand. Ported suites stay in Catch2 (vendored, docs/TESTING.md) so the port is reviewable against `legacy/`. `state` → `state` (2026-09-04) went the same way, except that the JSON codec was written afresh on yyjson (same wire format, spelled by the codec rather than the library) and the format identity became Keel's own (`KLST` magic, `keel-preset` id): no Substrate preset exists outside its tests, so nothing needs a compatibility path. `param` → `params` (2026-09-04) ported `Id`, `Mapping`, `Descriptor` (as `Spec`) and `Layout` (as `Table`) with their suites; `ParameterSet` was not ported — the ADR-0007 pipeline replaces it, and its behavioural tests were carried over onto the new API where the behaviour survives. `tools/offline_host` → `render` (2026-09-04): block plans, WAV I/O and the scenario format ported; the block loop rebuilt on `processor::Instance`; the noise and echo examples ported as Keel models; the parametric-echo example left behind (its tests exercised `ParameterSet`, which the params suite now covers). Frame counts inside ported modules keep Substrate's signed `Frames`; the boundary to the unsigned counts in `audio` is settled when `processor` is ported.

## Consequences

- ROADMAP M2–M4 and M12 shrink from implementation to porting plus adaptation; the exit criteria stay.
- Two conventions coexist during the port (`substrate::` under `legacy/`, `keel::` elsewhere); the layering check ignores `legacy/`.
- Substrate's third-party choices (nlohmann/json, Catch2 via FetchContent without hashes) are replaced by Keel's dependency policy as each module moves.
- Substrate's uncommitted Phase 3 engine files are captured by the import so nothing is lost.

## Revisit when

The owner prefers Option B, or the port of any module proves more expensive than re-implementation (measured per module at the start of its port).

## Implementation notes (M12b, 2026-09-05): the granular port

`legacy/substrate/modules/granular` became `keel/grains` (docs/GRAINS.md) with these adaptations: Substrate's `core::Sample`/`SampleBank` and `Structure` are replaced by `SourceView`s the product sets per block (`grains::Sample` keeps the guard contract, `grains::LiveRing` the ring); `core::TickSegment` by `grains::Segment` on Keel's control grid; the renderer's partitions are the tasks of an `rt::TaskSet` through the M10 executor (bit-identical for any worker count, silence for an abandoned job); the snapshot goes through `rt::Mailbox`; capacities and counts use Keel's unsigned block-local types. Two things changed on the way: a ring source carries `headFrame` so a birth behind the write head rewinds the head to its own frame (Substrate measured the head at the segment end, which the block-plan test caught here), and `TempoSync`/`FollowWriteHead`/`Sequence` modes were folded into `BehindWriteHead` or dropped. The tests are a focused port (eleven cases) of Substrate's 4 300 lines; `legacy/substrate/modules/granular` may be retired once the spectral-grain bridge has a home.
