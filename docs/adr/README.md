# Architecture Decision Records

Format: Status · Context · Options · Decision · Consequences · Revisit when. A decision is changed by a new ADR that supersedes the old one; old ADRs are never edited except to mark them superseded.

| ADR | Title | Status |
|---|---|---|
| [0001](0001-language-and-toolchain.md) | C++20 baseline, toolchain minimums, no exceptions or RTTI | Accepted |
| [0002](0002-rings-and-dependency-rules.md) | Dependency DAG in rings instead of a strict layer stack | Accepted |
| [0003](0003-realtime-safety-enforcement.md) | Five-layer realtime safety enforcement | Accepted |
| [0004](0004-simd-and-dispatch.md) | In-house SIMD abstraction with multi-target compilation and runtime dispatch | Accepted |
| [0005](0005-sample-type-and-buffer-model.md) | float32 canonical, double per unit, planar buffers | Accepted |
| [0006](0006-event-model.md) | Typed event model with MIDI 2.0 resolution and note identity | Accepted |
| [0007](0007-parameter-pipeline.md) | Multi-stage parameter pipeline with per-block lanes | Accepted |
| [0008](0008-compiled-graph.md) | Describe-then-compile graph with immutable plans and atomic swap | Accepted |
| [0009](0009-multicore-execution.md) | Opt-in multicore execution with host thread-pool cooperation | Accepted |
| [0010](0010-format-adapters-and-first-adapter.md) | Isolated format adapters; CLAP first, VST3 second, AU third | Accepted |
| [0011](0011-ui-strategy.md) | In-house retained UI and GPU renderer behind a Painter boundary | Accepted (gated at M6) |
| [0012](0012-dependency-policy.md) | Dependency policy: default no, permissive only, isolated, vendored | Accepted |
| [0013](0013-build-system.md) | CMake with presets, Ninja, vendored builds, reproducibility rules | Accepted |
| [0014](0014-state-and-migration.md) | Versioned state documents with migration chains | Accepted |
| [0015](0015-error-handling.md) | Result-based error handling, no exceptions, no RTTI | Accepted |
| [0016](0016-testing-and-benchmark-gates.md) | Conformance, golden, fuzz and benchmark gates in CI | Accepted |
| [0017](0017-substrate-convergence.md) | Convergence with the existing Substrate code base (Keel absorbs Substrate) | Accepted (owner: go ahead, 2026-09-03) |
| [0018](0018-frame-count-types.md) | Unsigned block-local frame counts, signed absolute positions | Accepted |
| [0019](0019-spectral-engine.md) | Spectral engine timing (latency fftSize - 1), identity phase locking, peak-region pitch shift, the in-house FFT | Accepted |
| [0020](0020-partitioned-convolution.md) | Zero-latency partitioned convolution: direct head, levels growing by four run synchronously as executor tasks, pointer swap of responses | Accepted |
| [0021](0021-tooling.md) | Tooling: a Python command line over the C++ tools, products as first-class build trees | Accepted |
| [0022](0022-presets.md) | Presets: the state envelope as the file, a per-user library, a bar every editor gets | Accepted |
| [0023](0023-accessibility-model.md) | The accessibility model: identity, verbs, notification | Accepted |
| [0024](0024-installed-sdk.md) | The installed SDK: one set of helpers, a package without side effects, configurations that pair exactly | Accepted |
| [0025](0025-product-render-tools.md) | Build the offline host with the product through shared registration and renderer helpers | Accepted |
| [0026](0026-vst3-module-metadata.md) | Generate VST3 module metadata from the built factory | Accepted |
| [0027](0027-validation-evidence.md) | Preserve rejected state and collect automated lifecycle/validator evidence | Accepted |
| [0028](0028-generated-product-walkthrough.md) | Ship and exercise the generated product preview; share the preset-loading path | Accepted |
| [0029](0029-static-controller-pages.md) | Publish permanent controller pages from format-neutral product declarations | Accepted; host acceptance open |
| [0030](0030-antialiased-clipping.md) | Add exact first-order antialiased hard/cubic clipping with measured limits | Accepted |
| [0031](0031-bounded-wave-streaming.md) | Bound WAVE disk ranges and transfer page ownership between one reader and worker | Accepted; the page cache is experimental API (2026-09-14) |
| [0032](0032-native-rate-stream-sampler.md) | Share one cache across native-rate region voices with deterministic offline rendering | Accepted as experimental API (2026-09-14) |
| [0033](0033-fixed-rate-conversion.md) | Separate immutable fixed-ratio filter design from bounded streaming state | Accepted |
| [0034](0034-fixed-pitch-stream-sampler.md) | Integrate opt-in fixed-pitch voices with bounded rate history and explicit starvation telemetry | Accepted as experimental API (2026-09-14) |
| [0035](0035-stream-sampler-loop-crossfades.md) | Blend streamed loop tails/heads before SRC with bounded storage and explicit periods | Accepted as experimental API (2026-09-14) |
| [0036](0036-prepared-piecewise-waveshaping.md) | Prepare custom linear curves for bounded, numerically stable first-order ADAA | Accepted |
| [0037](0037-shape-preserving-cubic-waveshaping.md) | Shape-preserving C1 cubic curves and exact interval ADAA | Accepted |
| [0038](0038-measured-oversampled-shaping-composition.md) | Measured oversampling/ADAA composition with explicit fractional-delay limits | Accepted (example composition, experimental) |
| [0047](0047-resizable-editors.md) | Resizable editors: a product size policy, device pixels at the boundary, the size saved with the project | Accepted; real-host acceptance open. Amended 2026-10-21: an editor with nothing recorded opens within its monitor, at Inside your Head's finding |
| [0048](0048-windows-installer.md) | The Windows installer: Keel's own Setup program on Windows' own APIs, its identity the product's Spec, signing verified by Windows | Accepted; a fresh-machine installation with the owner's certificate open |
| [0049](0049-sidechain-inputs.md) | Sidechain inputs: one contract from the host to the model, enforced by the instance | Accepted (2026-09-17); the slice is being built |
| [0050](0050-background-jobs.md) | Background jobs: a shared, reference-counted pool of Worker threads with owner-scoped job groups | Accepted (2026-09-25), the owner's choice of option B; built in `keel::base` (`JobGroup`, `JobPool`) the same day. Proposed 2026-09-16 for High Wired Nerves' request (then MYCELIUM) |
| [0051](0051-static-realtime-verification.md) | Static realtime verification of the model layer: the framework annotates its model-facing API first, models opt in, dispatch becomes strict at 0.2 | Proposed (2026-09-16); RS-7's false claims corrected the same day |
| [0052](0052-one-version-source.md) | Keel's version is declared once, in the header the binaries compile: `CMakeLists.txt` parses `platform.hpp`, and the package version, the SDK's VERSION file, the bill of materials and `keel new`'s pin all derive from it | Accepted (2026-09-17) |
| [0053](0053-live-clock.md) | Live external streams: the framework maps each live block onto the machine's clock (`Block::live`, a filtered line from the instance's stream to `base::monotonicNanos`, null offline and under prefetch), and models never read one; RS-2, RS-4 and P5 amended | Accepted (2026-10-03), at Virtual Theremin's ask, which left the design to the framework |
| [0054](0054-engine-versions.md) | Engine versions: a product's DSP version is stored with its state (`"engineVersion"` in the envelope) and belongs to the state, so a project, an undo step and a preset each play on the version they were saved with, and only a sound made from nothing gets the current engine; the model is told with the state it loads and switches at that block boundary, without a restart | Accepted (2026-10-03) and built the same day, for the owner's option B; the preset reading is recorded as an assumption |
| [0055](0055-channel-bend-and-pressure.md) | A channel's bend and pressure: a note port may take them as raw MIDI 1.0 only, in every format (`NotePortSpec::channelVoice`, `ChannelVoice::RawOnly`), and may declare the range a tuning made from a bend is made at (`NotePortSpec::bendRangeSemitones`); a product that sets neither is delivered to as before | Accepted (2026-10-05), at Codex's ask for Glass Armonica; EARTHQUAKE's bend doubling in VST3 hosts found by reading |
| 0039–0046 | Codex's waveshaping-transition research: finite FIR alignment, compensated dry/wet paths, sample-timed mix ramps, a latency-matched blend, finite-history warmup, resident mode transitions, signal-dependent transition analysis, causal peak-limited ramps | Withdrawn from main 2026-09-14: the work failed its own promotion gates. The texts are on branch `archive/codex-2026-09-12`; the numbers are not reused |
| [0057](0057-linked-spectral-frames.md) | Same-frame linked spectral decisions: an additive `processLinked` callback sees all channels before synthesis, with existing latency and bounded preallocated scratch | Accepted for isolated implementation (2026-10-07); Windows qualification required before integration |
| [0059](0059-graphics-device-loss.md) | A graphics device that goes away: the renderer notices, makes the device again (hardware, then the software rasteriser) with every target and atlas a caller holds still valid, and a window's failed frame is owed, told of once and tried again whole | Accepted (2026-11-12), the owner's choice of option A in the framework review of 2026-11-11. 0056 and 0058 are numbers taken on branches that are not on main |
