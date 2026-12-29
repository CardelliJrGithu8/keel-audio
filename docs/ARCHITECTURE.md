# Keel — Architecture

Status: Phase 2 baseline (2026-09-03), since implemented on Windows; STATE.md records what exists per module, and anything marked *planned* below is not built. Decisions with alternatives are recorded in [docs/adr](adr/README.md). Requirement IDs (R-…) refer to [the Phase 1 document](research/01-landscape-and-requirements.md).

## 1. What Keel is

Keel is a cross-platform C++20 framework for building professional audio products: plugins (CLAP, VST3, AU), standalone applications, instruments and experimental DSP systems. It is a platform, not a plugin: products are thin layers over reusable engines, and the framework owns realtime safety, processing, parameters, modulation, events, formats, UI and tooling.

Three commitments define it:

1. **Realtime safety by construction.** Realtime code is typed, annotated, verified at compile time where the toolchain allows, interposed at runtime in guarded builds, and tested by conformance suites.
2. **Describe, then compile.** Graphs, parameter tables, modulation matrices and voice structures are described declaratively off the realtime thread and compiled into flat, immutable, cache-friendly plans that the realtime thread executes.
3. **Measured performance.** SIMD, batching and multicore are foundational, and every performance claim is backed by a benchmark stored as data.

## 2. Design principles

| # | Principle | What it forbids |
|---|---|---|
| P1 | The realtime thread only executes plans built elsewhere | Allocation, locking, I/O, lazy initialisation and unbounded work in `process` |
| P2 | Ownership and threads are explicit | Hidden globals, singletons with lazy state, shared mutable state without a declared protocol |
| P3 | Data-oriented layouts in hot paths | Pointer-chasing per sample, virtual dispatch per sample, arrays of structs for batch state |
| P4 | Zero-cost abstractions | Wrappers that add copies, type erasure in per-sample paths |
| P5 | Everything is offline-renderable | Behaviour that depends on wall-clock time, devices, or host presence |
| P6 | Products are format-unaware | Any SDK type, header or concept outside its adapter |
| P7 | Small modules with declared dependencies | Cycles, "utility" dumping grounds, giant headers |
| P8 | No premature abstraction | Interfaces with one implementation and no test double; generic layers without a second user |
| P9 | Minimal, permissive, replaceable dependencies | Copyleft in shipped code, dependencies that shape public API |
| P10 | Benchmarks before optimisation | Performance claims without numbers |

P5 and a live stream (2026-10-03, ADR-0053): a product played live by a camera or a controller of its own may place that stream by its capture times while a block is processed live, through `Block::live`. Offline that line does not exist, and the product plays the record it kept of what the stream did (automation, or its own state). So everything stays offline-renderable; what is live is what a player does, as a microphone's signal is.

## 3. Layering: analysis of the proposed stack and the replacement

The brief proposed eleven layers (foundation → realtime primitives → DSP maths → audio engine → modulation/parameters → MIDI/events → plugin formats → graphics/UI → application → tooling → optional engines). Four problems with a strict stack:

1. **False ordering.** Events and parameters sit *above* the audio engine in the proposal, but the engine consumes them; they must be below it. Tooling is not a layer at all: benchmarks and tests attach to every ring.
2. **Conflation.** "Audio engine" mixes three things with different owners: the processing graph (product-neutral, realtime), the hosting contract (what adapters talk to), and audio device I/O (platform-specific, standalone-only).
3. **Optional engines as the top layer.** Voice, grain and spectral engines are mid-level libraries used *by* products, not a cap on the stack; the UI and format adapters must never depend on them.
4. **A "platform" layer.** Platform code belongs inside each module that needs it (windowing inside UI, devices inside devices, threads inside base), selected by the build. A central platform layer becomes a dumping ground and hides which modules are actually platform-specific.

Replacement: a **dependency DAG organised in rings**. Rings are orientation; the enforceable rule is the explicit dependency list of each module, checked to be acyclic by the build (§17).

```
Ring 6  Shop      tools · tests · benchmarks · examples · docs · keel/testing · keel/bench
Ring 5  Edge      formats/{clap,vst3,standalone} · devices · app      (formats/au planned, M11)
Ring 4  Surface   ui/{paint,text,core,gpu,platform,widgets,bind,hotreload}   (ui/audio planned)
Ring 3  Engines   voices · sampler · grains · spectral · conv      (optional)
Ring 2  Control   params · mod · graph · processor · render · presets
Ring 1  Signal    audio · audiofile · events · state · dsp · image
Ring 0  Ground    base · rt · simd
```

Rules:

1. A module depends only on modules in lower rings or on explicitly listed peers in its own ring; there are no cycles.
2. Ring 2 peer edges are exactly: `processor → params`, `mod → params`, `graph → params, processor`, `render → params, processor`, `presets → params, processor`. A compiled plan is wrapped as a `graph::PlanModel` that satisfies `processor::Model`, so `processor` and `render` never include `graph`. `params` owns the `ModulationInput` buffers that `mod` fills, so `params` never depends on `mod`.
3. `ui` never depends on processor instances, `graph` internals or engines. It talks to processors only through `processor::ControlBridge` and typed `processor::Feeds`; it may use `dsp` algorithms on the UI thread (analyzer FFTs); `ui/bind` may declare edges to the control-side facets that optional modules expose (`mod::MatrixSurface`; `graph::PatchSurface` is planned, not built). (2026-09-16: `ui/bind`'s `Editor` holds a `processor::Instance`; whether the rule or the code changes is an open decision.)
4. `formats/*` and `devices/*` depend only on core modules (`base`, `rt`, `simd`, `audio`, `events`, `state`, `params`, `processor`, `render`), never on `graph`, `mod`, engines, `ui` or each other; `formats/standalone → devices` is the single exception. The host-thread-pool worker source is an `rt` interface so that adapters implement it without depending on `graph`. (2026-09-16: `formats/clap` and `formats/vst3` include `presets` always and `ui` headers under `KEEL_HAS_UI`; the layering check does not see these adapters; an open decision.)
5. Engines never depend on `ui` or `formats`; `voices` depends on `mod` for the shared `VoiceSlot` abstraction. `sampler` uses `voices` allocation and the Ring 1 audio-file cache, sharing it on one audio owner.
6. Platform code lives inside the module that needs it; there is no platform layer.

## 4. Module catalogue

Namespace convention: `keel::<module>`. Include path: `<keel/<module>/...>`. "RT" marks code that may run on realtime threads and is held to [REALTIME_SAFETY.md](REALTIME_SAFETY.md).

### Ring 0 — Ground

**`base`** (core, mixed RT/non-RT, split by header). Platform and compiler detection and the `KEEL_RT`/`KEEL_BLOCKING` attribute macros; CPU feature detection; assertions and contract checks (`KEEL_ASSERT`, `KEEL_EXPECT`, `KEEL_VERIFY`); the `NonRealtime` capability token; the realtime thread registry (fixed table keyed by OS thread id, RS-1) and the **RT guard** (violation reporting, `ScopedAllow`, and the `operator new/delete` interposition compiled into guarded artifacts, RS-8); non-RT logging; error type `Result<T, Error>`; memory: aligned allocation, `Arena` (bump), `Pool<T>`, `FixedVector<T, N>`, `BoundedVector<T>` (capacity fixed at construction), `StaticString<N>` with realtime-safe number formatting; threads: `Thread` with priority (realtime through MMCSS, time-constraint or SCHED_FIFO; below normal on Windows) and affinity; background jobs for the Worker role (§5): one shared pool of Worker threads per binary, started by the first owner's `JobGroup` and joined at the last one's close, with per-owner cancellation, priorities and deadlines (`JobGroup`, `JobPool`, ADR-0050), built on `ConditionVariable` and the owning callable `OwnedFunction`; time: monotonic clock, cycle counter; `Mutex`, `ConditionVariable` and `File` wrappers checked by the guard; filesystem, dynamic libraries, UUID/hash/ids, string and UTF-8 utilities, image decoding interface, versioning. Non-RT facilities require the `NonRealtime` capability (§5). The registry and guard live here rather than in `rt` because the token's debug check and the allocation interposition need them below everything else.

**`rt`** (core, RT). The realtime spine: the `Realtime` capability token (re-exporting `NonRealtime` from `base`), `RealtimeThreadContext` (per-thread arena, telemetry and deferred log, created on Control) and `RealtimeScope` (callback entry: registers the thread, enables flush-to-zero, resets the arena, times the block; the token carries role, arena, log and telemetry, and no thread-local storage is used anywhere on realtime paths), `BlockArena` (reset per block), lock-free primitives: `SpscQueue<T>`, `Inbox<T>` (one SPSC lane per registered producer, sequence-numbered), `Mailbox<T>` (latest-value triple buffer), `GenerationSet` (per-realtime-thread finished generations) and `Handoff<T>` (single pending slot with exchange semantics, generation-tagged retire lane, reclamation once every attached realtime thread has finished), `SharedRef<T>` (immutable shared data with atomic reference counts touched only by non-realtime roles), `AtomicValue<T>`; `WorkerSource` (interface over own realtime worker pools and host-provided thread pools), `TaskSet` and `Executor` (tasks in levels, the per-block policy) and `wakeWorkers` (the single per-platform wake primitive) — implemented in M10 (docs/MULTICORE.md) with `WorkerPool` as the own pool; `RtLog` (deferred formatting; records carry static message text and numbers); `Telemetry` (blocks, deadline misses, block-time statistics, drop counters).

**`simd`** (core, RT). `Vec<T, N>` with `N ∈ {4, 8, 16}` and `native<T>`; masks; load/store (aligned, unaligned, masked tail); arithmetic, FMA, min/max/abs/select/compare; interleave/deinterleave shuffles; horizontal reductions; vectorised approximations (exp, log, sin/cos, tanh, pow2); per-target namespaces and the dispatch table; scalar fallback. Multi-target compilation rules are in ADR-0004.

### Ring 1 — Signal

**`audio`** (core, RT). `SampleFormat`, `ChannelLayout` (named speaker sets, ambisonic order/normalisation, discrete-N), `BusLayout`; `View<T>` (planar, mutable) and `ConstView<T>` with `slice(frames)`, `channels(first, count)`, `channel(i)`; `Interleaved<T>` view for edges; `Buffer<T>` (owning, 64-byte aligned, padded to the widest vector); conversion kernels (interleave, format, dither at integer edges); block iteration helpers. No DSP here.

**`events`** (core, RT). `Event` (tagged union: note on/off/choke/end, note expression, parameter value, parameter modulation, MIDI 1.0 bytes, UMP words, sysex reference, transport), `NoteId` (host id, key, channel, port; wildcard rules), `Stream` (fixed capacity, ordered by frame offset, stable), `Transport` (tempo, signature, PPQ position, loop, play/record state, sample position), codecs: MIDI 1.0 ↔ `Event`, UMP ↔ `Event`, `MpeDecoder` (zones, per-channel state → note expression), `EventRouter` helpers.

**`state`** (core, non-RT). `Tree` and `Value` (typed tree: bool, int64, double, string, blob, array, nested tree); the codecs `binary::encode/decode` (tagged, length-prefixed, versioned) and `json::encode/decode`; `Schema{moduleId, version}`; `Migrations` (one-version-forward steps run as a chain); validation with bounds and size limits; unknown-key preservation for forward compatibility. Fuzzed.

**`image`** (core, non-RT). `Image` bitmaps (RGBA8, Gray8) and codecs behind a Keel interface (stb_image vendored privately): decoding with size limits before any allocation, PNG encoding, comparison for screenshot tests. Used by `ui/paint` (`ImageStore`, the pictures an editor computes), `ui/gpu` (readback, image atlas) and by tools.

**`dsp`** (core, RT). Unit shape: `prepare(NonRealtime&, Setup)`, `reset()`, `process(...)`, each testable and benchmarkable alone. Families: kernels (fill, copy, scale, mix, ramp, clip, sum, dot, interleave), oscillators (polyBLEP, minBLEP tables, mip-mapped wavetables, noise), filters (biquad DF1/DF2T, SVF linear and nonlinear, ladder, one-pole, allpass, FIR/IIR design), `Fft` interface with in-house radix-2/4 real and complex transforms and optional backends, windows, convolution (direct, uniform and non-uniform partitioned), resampling and oversampling (windowed-sinc, polyphase, half-band cascades), interpolation (linear, cubic, Lagrange, sinc tables), waveshaping and nonlinearities (ADAA), dynamics primitives (detector, gain computer, lookahead), envelope followers, RMS/peak meters, delays (integer, fractional, allpass-interpolated), modulation effects blocks, envelopes (ADSR, multi-segment), smoothers, denormal control, approximations, random (counter-based and xoshiro-class generators). Every hot kernel is written against `simd::Vec` with multi-target dispatch.

### Ring 2 — Control

**`params`** (core, RT + non-RT). `Spec` (constexpr: id string → 32-bit hash `ParamId`, kind, range, mapping, unit, default, flags including per-note-modulatable scopes and bypass, group); `Table` (all specs of a processor, collision-checked, always containing the framework-owned bypass parameter); `Mapping` (linear, skewed, logarithmic, stepped, enumerated, custom function pair); formatting/parsing; `ValueStore` (one authoritative plain value per parameter as an atomic, written last-wins by Control edits, preset loads and host value events; per-note override slots for per-note-addressable parameters); `AutomationInbox` (sample-accurate host value and modulation points, plain domain); `Smoother` policies; `Lane` (per-block delivery: constant, breakpoint segments, or per-sample buffer); `ModulationInput` (SoA buffers that `mod` fills, global and per-voice); `Pipeline` computing final lanes from value trajectory, smoothing, internal and host modulation (§7); edit generations and gesture tracking; host-exposure metadata; migration hooks.

**`mod`** (standard-optional, RT + non-RT). Sources (`Lfo`, `Envelope`, `Mseg`, `Follower`, `Random`, `MidiSource`, `Macro`, `Expression`, `NoteSource`, `Math`), `VoiceSlot` (the per-voice identity shared with `voices`), `Matrix` (editable, many-to-many, global and per-voice scopes, depth, polarity, curve, smoothing), compiled `ModPlan` (sparse per-destination source lists in SoA batches writing into `params::ModulationInput`), audio-rate lanes, control-rate evaluation on the fixed absolute-position grid, `MatrixSurface` (control-side facet for editors), visualisation feed via `processor::Feeds`. M9 status (docs/MODULATION.md): `Matrix`/`Plan`/`Runtime` with `Lfo`, `Envelope`, `Random`, `Macro`, `Controller` and `NoteValue` sources, scalar per-voice sums held per control interval, tick-stamped controller changes and `TickHistory`; `Mseg`, `Follower` and `Math` followed in M26, `MatrixSurface` in M30 and SoA batches (envelopes and sums) in M32; audio-rate lanes are not yet built.

**`graph`** (standard-optional, non-RT compile / RT execute). `Patch` (editable: nodes, typed ports, connections, feedback edges with delay declared in samples, oversample groups, bypass flags), `Compiler` (validate, cycle detection, latency propagation and compensation, buffer assignment by liveness, step scheduling, task partition), `Plan` (immutable: buffer slots, steps, tasks, node instances with separately owned state blocks), `PlanModel` (wraps a plan as a `processor::Model`, the only way products and `render` execute plans), execution through `rt::Executor` (serial, or the compiler's task partition through an `rt::WorkerSource` when the block brings workers; M10), `PlanSwap` (publish/adopt/retire protocol over `rt::Handoff`), `NodeRegistry`, built-in nodes (mixer, gain, delay line, splitter, sidechain tap (planned), oversampler, meter tap), `PatchSurface` (control-side facet for editors; planned, not built).

**`processor`** (core). The hosting contract: `Spec` (identity, version, categories, bus configurations with a finite set of supported layouts and a negotiation function `negotiate(proposal) → accepted | counter-proposal`, note ports with dialects, parameter table including the framework-owned bypass parameter, capabilities, state schema), concept `Model` satisfied by a product type, `Instance` (type-erased runtime wrapper adapters and hosts use) with the lifecycle `configure → activate → (process | flush)* → deactivate`, `Configure` (sample rate, sample format, minimum and maximum frames, negotiated layout, per-bus activation, render mode, `NonRealtime&`), `Block` (the per-callback context: every configured bus with per-channel constant masks in and out, the inputs normalised by the instance so that a bus a host deactivated, omitted or filled only partly arrives as silence at its configured width (ADR-0049, docs/PLUGIN_FORMATS.md §6), event in/out streams, parameter lanes, transport, frames, mode flags such as prefetch and steady time, `Realtime&`; returns a `Status` of continue, tail or sleep), `flush` (parameter and event traffic without audio, callable with either token while active or inactive), `StateContext` (preset, duplicate, project, and undo for `History`'s in-memory snapshots, which no format passes) on save and load, `ControlBridge` (thread-safe bridge for UI and host: parameter edits with gestures and edit generations, state notifications), `Feeds` (typed lock-free channels: meters, audio taps, voice info, modulation values, deadline statistics, and a product's own gauges and counters for what none of those describes), `HostLink` (plugin-to-host requests injected by the adapter: restart, latency and tail changed, parameter rescan, state dirty, main-thread callback, editor resize), capability query, `Editor` hooks, and the framework-run bypass crossfade with optional latency-preserving delay around `process`, which takes its dry signal before the model runs. A host may process in place, sharing an input's samples with an output: a model that declares `CapabilityInPlace` works on them, and for any other the instance copies such an input before the model reads it (2026-10-05). No SDK, no UI toolkit dependency.

**`render`** (core, non-RT driver of RT code). The free functions `render::render` and `render::runScenario` (drive an `Instance`, plans included through `graph::PlanModel`, with scripted events, automation and transport, arbitrary block partitioning, produce buffers/files), the `render::simulate*` functions (`simulateAll`; emulate host behaviours for tests: layout negotiation, bus activation, state round-trips with contexts, flush while inactive, reset storms, host requests), golden comparison utilities with tolerance policies.

### Ring 3 — Engines (optional)

**`voices`**: `VoicePool`, `VoiceBatch<W>` (SoA state for W voices, masks for inactive), allocation and stealing policies (oldest, quietest, lowest, highest, round-robin), note priority, MPE and note-id binding, unison/detune spread, per-voice modulation batches, optional per-voice `graph::Plan`, voice-count telemetry. M9 status: `Allocator` (the Substrate port) and `Pool` (events queued for their control tick, unison, MPE and note-id routing, runtime hooks, telemetry) exist; `VoiceBatch<W>`, per-voice plans and note priority are not yet built.

**Custom nonlinear curves (M61, Ring 1 `dsp`)**: `PiecewiseCurve` prepares fixed-storage continuous linear transfers with constant tails; `AdaaWaveshaper<float/double>` borrows one immutable curve per independent channel history. A local segment-area tree avoids unstable global-antiderivative subtraction. `CubicCurve` adds C1 shape-preserving interpolation and exact local cubic averages, selected by the waveshaper's second compile-time parameter (default linear). The installed curve-shaper example composes these units with the 1x/2x/4x `Oversampler` in experimental example code that reports its fractional nominal delay; no stable wrapper, graph/adapter latency compensation or live mode switching is provided. See docs/PIECEWISE_WAVESHAPING.md, docs/CUBIC_WAVESHAPING.md, docs/OVERSAMPLED_WAVESHAPING.md and ADR-0036/0037/0038.

**`sampler`** (M56-B1..B3, experimental API): `StreamSampler` with immutable WAVE regions, one shared cache on one audio owner, native-rate or fixed-pitch polyphony, loops with optional overlaps, sample-accurate notes, envelopes, deterministic stealing, seeks and a separate NonRealtime offline path; it depends on `voices` for note allocation and on the Ring 1 audio-file cache. See docs/STREAM_SAMPLER.md, including what a product still needs, and ADR-0032/0034/0035. Fixed-ratio conversion is `dsp::RateConversionPlan`/`RateConverter<float/double>` (docs/RATE_CONVERSION.md, ADR-0033).

**`grains`**: `GrainPool` (SoA), `Scheduler` (stochastic, seeded counter-based RNG keyed by grain index for thread-order independence), `Renderer` (batch SIMD, gather from sources, chunk-owned accumulation reduced in chunk order), window tables, sources (sample, live ring, freeze snapshot), pitch/position/size/direction/pan modulation, density and stretch controls, spectral-grain hook into `spectral`. M12 status (docs/GRAINS.md, the Substrate port of ADR-0017): `GrainPool`, `Scheduler` (absolute-phase Density/Rate/External triggers, gates and triggers at exact frames, derived randomness with frozen purposes, four steal policies), `Renderer` (partitions as executor tasks, chunk-owned accumulators reduced in order, Linear/Hermite4/Sinc8/Sinc16), `GrainEngine` (sample-accurate births by birth frame, the gain ramp on the control period, the snapshot mailbox), `Sample` and `LiveRing` sources with the head rewound to the birth frame; Linear and Hermite4 grains in SIMD batches since M20, each grain starting at its own frame inside one pass per segment since M21; not yet: tempo sync, feedback/external rings, per-grain filters, spectral grains.

**`spectral`**: `Stft` (analysis/synthesis windows, hop, plan cache), `FrameRing`, `PhaseVocoder` (unwrap, instantaneous frequency, phase locking), operators (freeze, mask, remap, shift, morph), `Resynth` (sinusoidal), multi-channel frame parallelism. M12 status (docs/SPECTRAL.md, ADR-0019): `FrameRing` with the block-independent latency `fftSize - 1`, `Stft` with weighted overlap-add reconstruction and a per-channel frame handler, `PhaseVocoder` with identity phase locking, `applyMask`/`shiftSpectrum`/`scaleSpectrum` (peak-region)/`morphSpectra`, `pickPeaks` and `OscillatorBank`; channels run in sequence (task parallelism and time stretching not yet). Since 2026-09-25 also `ShifterContext` and `VoiceShifter`, a sampler voice's pitch shifter reading an `audio::View` (the module's one edge into `audio`), promoted from Spectral Scrambler for it and A Moment In Time to share (docs/SPECTRAL.md §8).

**`conv`**: partitioned convolution engine with background partition scheduling on RT workers, IR management through `rt::Handoff`, true-stereo and multichannel matrices, latency reporting. M13 status (docs/CONVOLUTION.md, ADR-0020): `Scheme` (a direct head, levels growing by four with three partitions each, every level's offset at least its size), `ImpulseResponse` (head taps and per-partition spectra in the duplicated layout, built off the audio thread, immutable, swapped per block), `Convolver` (push / level tasks / head / reduce as one executor job into staged output; zero latency; bit-identical under every block plan and worker count; a failed job is silent and the engine resets itself). Not yet: tail levels a block ahead, an in-engine crossfaded swap, a vectorised head, a product on it.

### Ring 4 — Surface

**`ui/core`**: `Element` tree, layout (constraint/flex model), styles and `Theme` tokens, invalidation and damage, input dispatch (hit test, capture, focus, keyboard, drag-and-drop), animation clock, semantic (accessibility) tree.
**`ui/paint`**: `Painter` API recording a display list: paths, strokes, gradients, images, text runs, clips, layers, effects; `ImageStore`, the CPU copies of the pictures a list's image ids name, which every renderer uploads from (docs/UI_DESIGN.md §4).
**`ui/gpu`**: renderer consuming display lists; backends D3D11 (Windows), Metal (macOS), OpenGL 3.3 then Vulkan (Linux); glyph and image atlases; MSAA/coverage anti-aliasing.
**`ui/text`**: shaping and glyph rasterisation behind interfaces; first implementation on FreeType + HarfBuzz; platform text later.
**`ui/platform`**: windows, host-parent embedding (HWND, NSView, X11 id), DPI, vsync/frame pacing, clipboard, drag-and-drop, accessibility bridges (UIA, NSAccessibility, AT-SPI).
**`ui/widgets`**: knob, slider, button, toggle, combo, list, tree, text field, menu, tabs, scroll, splitter.
**`ui/audio`** (planned): meters, waveform, spectrogram, analyzer, modulation displays; fed from `rt::Mailbox`/`SpscQueue` only.
**`ui/bind`**: binding elements to `processor::ControlBridge` parameters and state, to `processor::Feeds`, and to the declared control-side facets (`mod::MatrixSurface`; `graph::PatchSurface` is planned, not built).
**`ui/hotreload`**: layout and theme file watching and subtree rebuild (development builds).

### Ring 5 — Edge

**`formats/clap`**, **`formats/vst3`**, **`formats/au`** (planned, M11), **`formats/standalone`**: adapters translating host concepts to `processor::Instance` (§11). Each owns its SDK usage, entry points, bundle layout and packaging CMake.
**`devices`**: `DeviceManager`, enumeration, stream configuration, RT callback thread creation; backends `wasapi`, `asio` (optional, needs the SDK), `coreaudio`, `alsa`, `jack`, `pipewire`; MIDI backends `winmidi` (Windows MIDI Services with WinMM fallback), `coremidi`, `alsaseq`.
**`app`**: standalone shell: device settings, routing, session persistence, window management, menus; hosts a `processor::Instance` through `formats/standalone`.

### Ring 6 — Shop

**`tools`**: `keel` CLI (Python): `new`, `validate`, `render`, `bench`, `trace`, `profile`, `package`, `sign`, `params export`; C++ validator host and benchmark runner; resource embedder; preset schema exporter; the Windows installer (`tools/installer`: the Setup program and `keel-pack`, docs/INSTALLER.md).
**`tests`**: conformance suites (processor, DSP unit, graph node, RT guard), fuzz targets.
**`benchmarks`**: cross-module suites and committed baselines.
**`examples`**: reference chain, simple EQ, mono synth, granular sketch, spectral freeze.

## 5. Thread model

| Role | Who | Realtime? | Typical entry points |
|---|---|---|---|
| **Realtime** | Host audio callback thread; Keel DSP worker threads; device callback threads | Yes | `Instance::process`, `Instance::reset`, `Plan` tasks |
| **Control** | Application/UI main thread; host main thread | No | configure, state save/load, parameter edits, UI |
| **Worker** | the job pool's threads, which run owners' `base::JobGroup` jobs (ADR-0050), and threads a product starts with `base::Thread` | No; a job may open a realtime scope for an offline render and closes it before it returns | file loading, preset scanning, FFT plan building, graph compilation, IR preparation, a product's generation and analysis |
| **Foreign** | Any other host thread (e.g. state save during playback from a non-main thread) | Treated as non-RT, possibly concurrent with Control | adapter-serialised non-RT calls |

Capability tokens make the role explicit in code: RT entry points receive `rt::Realtime&` (carrying the thread role, block arena, RT log and telemetry; nothing lives in thread-local storage, which is forbidden on realtime paths), non-RT APIs that allocate or block require `const base::NonRealtime&`. Tokens are constructed only by thread entry points (adapters, device backends, `render`, test helpers), so a product cannot call an allocating framework API from `process` without the compiler objecting. All non-realtime entry points of an instance are serialised by one non-realtime mutex that realtime code never touches. A job on the pool is not an entry point: it works on what it owns and never takes that mutex (REALTIME_SAFETY.md RS-14). Enforcement layers beyond the type system are in REALTIME_SAFETY.md.

Communication matrix (the only allowed mechanisms):

| From → To | Mechanism |
|---|---|
| Control → Realtime | `Inbox` (per-producer SPSC lanes, sequence-numbered edits) for commands and parameter edits; `Mailbox` for latest-value snapshots; `Handoff` (single pending slot with exchange semantics) for new plans, samples, IRs |
| Realtime → Control | `SpscQueue` for events, meters, telemetry; `Mailbox` for latest values; retire lane of `Handoff` for reclaimed objects |
| Realtime → Realtime workers | Plan task counters, bounded spin, kernel wake signals; never a wait on a non-RT thread |
| Worker → Realtime | Never directly: a job never writes state the audio thread reads; its results reach the audio thread through the `rt` primitives (`Handoff`, `Mailbox`), which its owner chooses (ADR-0050 rule 7) |
| Foreign → anything | Serialised with Control by the instance's non-RT mutex that RT never touches; writes funnel into one registered Foreign lane of the `Inbox`; reads of RT-owned state go through snapshots |

## 6. Processing model: one block

```
host callback ──► adapter (RT thread)
  1. rt::RealtimeScope (over the thread's rt::RealtimeThreadContext): thread registration, FTZ/DAZ, telemetry start (the token carries the role)
  2. map host audio pointers ─► audio::View per active bus with per-channel constant masks
     (zero copy where the host owns the buffers; AU renders into unit-owned buffers, §11)
  3. translate host events ─► events::Stream in (notes, expression, MIDI, transport)
  4. translate host parameter and modulation events ─► params::AutomationInbox (sample-accurate, plain domain)
  5. drain Control inbox (parameter edits, commands, plan handoffs)
  6. params::Pipeline computes Lanes (value trajectory ⊕ smoothing ⊕ internal and host modulation)
  7. processor::Block assembled (buses, masks, events in/out, lanes, transport, frames, mode flags, Realtime&)
  8. Instance::process(Block) ─► product model or graph::PlanModel ─► nodes;
     the framework applies the bypass crossfade around it; returns Status (continue | tail | sleep)
  9. events::Stream out ─► host (notes out, MIDI out, parameter and gesture events); output constant masks set
 10. publish the finished generation; retire old plans/objects to the retire lane; telemetry end

without audio (host idle or instance inactive): adapter ──► Instance::flush(events in, events out)
```

Product code sees `processor::Block` and nothing else. Parameter access is by `ParamId` through lanes; the recommended pattern is segment iteration: the framework splits the block at automation breakpoints and events, and the product processes each segment with constant or linearly ramped values, keeping sample accuracy without per-sample parameter reads. Plugin-to-host requests (restart after a latency change, parameter rescan, state dirty, main-thread callback, editor resize) go through `processor::HostLink`, which each adapter implements with its format's mechanism; a latency change therefore follows the host's protocol (request a restart, be deactivated, report the new latency, be reactivated) rather than happening mid-stream.

## 7. Parameter value pipeline

Hosts have no "automation ended" event: whatever value a host last delivered *is* the parameter value, and every format expects `save` and the UI to agree with it. The pipeline therefore keeps one authoritative **value** per parameter and treats the host's points, each at its own frame, as the way that value changes inside a block. Modulation is the only separate, non-destructive store.

```
UI edit / preset load ──► value (plain, atomic; written by Control under the edit protocol)
host value events ──────► automation points (sample-accurate) ─► trajectory inside the block;
                                                                 the last point becomes the new value
                                                                     │
                                  smoother (policy per parameter: none | linear | exponential | slew)
                                                                     ▼
internal modulation (mod engine; normalised by default, plain opt-in) ─► applied before mapping
host modulation (plain delta, CLAP semantics: value heard = value + amount) ─► applied after mapping
                                                                     ▼
                                                        clamp to range ──► final plain lane
```

- **Value**: plain-domain, one per parameter, plus per-note override slots for parameters flagged per-note-addressable. Written by Control (UI edits, preset load) and by host value events (automation or host-side user edits), last write wins at block end. Presets and host state store values without modulation.
- **Host trajectory**: a point lands at the first control tick at or after its frame and is a target for the parameter's smoothing, so a smoothed lane follows a host's curve on the control grid with the lag its smoothing sets. A parameter with no smoothing (or a stepped mapping) that is not per-note steps at the point's own frame instead, so a note starting on that frame hears it. The last point becomes the value, so nothing snaps back when a host stops sending points. Both are the same under every block plan (ADR-0007, amended 2026-09-30 and 2026-10-09; this line said "sample-accurately, with linear ramps" until then, which the pipeline never did).
- **Internal modulation** (`mod` engine): sums in the normalised domain by default (a depth of 0.5 means half the range, musically sensible for skewed and logarithmic mappings) and is applied before mapping; per-parameter plain-domain opt-in; computed per `VoiceBatch` in SoA form for per-voice destinations.
- **Host modulation**: CLAP parameter-modulation events are plain-domain deltas added after mapping, exactly as the format defines them; VST3 and AU cannot express modulation, so it is internal-only there. Host modulation can be addressed to a note id, key, channel or port; such parameters carry per-voice lanes.
- **Control rate**: control-rate sources and lanes evaluate on a fixed interval aligned to the absolute sample position (default 32 samples, configurable), never once per host block, so results do not depend on how the host partitions blocks (RS-12b).
- **Edit protocol** (UI → host): every parameter has an edit generation counter. A UI gesture (begin, changes, end) updates the value immediately and is forwarded by an adapter-defined path: the CLAP adapter emits gesture and value events from `process` or `flush` and asks the host for a flush through `HostLink` when idle; the VST3 adapter reports edits to the host on the control thread and the host remains authoritative; the AU adapter notifies parameter listeners. What waits for the adapter is state per parameter, not a queue of events: the latest value and whether a gesture opened or closed, drained in time bounded by the table and never lost (until 2026-09-30 a 256-event queue dropped the newest when full). While a gesture is active for a parameter, incoming host values for it are ignored; afterwards host values overwrite the value. A VST3 host's echoes of reported values are recognised by value in the adapter and dropped (ADR-0007's amendment of 2026-09-30). Edits that originate from internal MIDI mapping are flagged do-not-record so hosts do not write automation for them.
- The pipeline is deterministic and block-partition-independent: smoothers advance by exact frame counts and trajectories are anchored to absolute sample positions.

## 8. Graph: describe, compile, execute

`Patch` is the editable description. `graph::compile(const Patch&, const NodeRegistry&, const Setup&) → CompileResult` runs off the realtime thread:

1. Validate port types, arity and layouts; insert implicit adapters where declared (channel up/down-mix, control-rate to audio-rate).
2. Cycle detection (strongly connected components); a cycle is legal only if it passes through a feedback edge, which becomes a delay expressed in samples (at least the configured maximum block size, or the larger declared value) aligned to the absolute sample position, so the loop delay does not change with the host's block size.
3. Latency propagation along the longest path; compensation delays inserted at merge points when the patch asks for alignment.
4. Buffer assignment by liveness: each audio edge gets a slot; slots are reused when their last consumer has run; in-place processing where a node declares it.
5. Step scheduling: topological order tuned for cache locality (consumers scheduled close to producers).
6. Task partition for multicore: independent subtrees become tasks with dependency counters; the serial plan is always valid.
7. Oversample groups compile into nested plans with up/down-sampler steps; bypass compiles into copy/crossfade steps.

`Plan` is immutable once published. Node instances are owned by the plan; their `prepare` ran during compilation with a `NonRealtime&`. Publication: Control writes the plan into the `Handoff` pending slot (atomic exchange; a superseded plan that was never adopted returns to Control for deletion); the audio thread adopts it at the next block boundary and pushes the previous plan to the retire lane tagged with the current generation; Control deletes it once every registered realtime thread has published a later generation (REALTIME_SAFETY.md RS-6). Node state continuity across plans (delay lines, filters) uses separately owned *state blocks*: at adoption, on the audio thread, a node with a stable identity takes the previous node's state block by pointer swap after a layout check, an O(1) operation; the compiler never reads the state of a running plan (RS-16). Task-boundary buffers are task-owned and workers use per-worker scratch, so a task abandoned because its worker stalled cannot corrupt the next block (ADR-0009).

## 9. Memory model

| Lifetime | Mechanism | Owner |
|---|---|---|
| Configuration-time | `Buffer`, `Pool`, node instances, lanes, streams, all sized from `Configure` (max frames, max events, max voices) and pre-faulted | `Instance` / `Plan` |
| Block | `rt::BlockArena` reset at block start; for scratch views and temporary tables | `Realtime` token |
| Message | Slots inside `SpscQueue`/`Inbox`/`Mailbox`; fixed at construction | queue |
| Shared immutable data (samples, wavetables, IRs) | `rt::SharedRef<T>`: atomic reference counts touched only by non-realtime roles; the `Handoff` slot and the retire lane hold strong references, and RT holds a borrowed pointer until the generation protocol releases it | Control |

Nothing on the realtime thread calls `new`, `delete`, `malloc` or any container growth. Overflow policies are explicit: event streams drop with a counter - the newest arrival, except that a release displaces the newest non-release rather than being refused (ADR-0006); voice pools steal; plan adoption is skipped (and retried next block) if the retire lane is full; when the host has stopped calling `process`, Control drains the pending slot and the retire lane itself after `deactivate`.

## 10. SIMD strategy (summary of ADR-0004)

- In-house `simd::Vec` typed abstraction; intrinsics per instruction set; scalar fallback; no external SIMD library.
- Hot kernels are compiled once per target (x86-64-v2 baseline, AVX2+FMA, optional AVX-512; NEON on ARM64) in per-target namespaces and selected at startup through a dispatch table.
- ODR hazard control: every header included by a multi-target translation unit is either target-namespaced or free of inline code that touches floating-point loops; a link-time symbol audit script fails the build on duplicate cross-target COMDAT symbols.
- Voices, grains and modulation use SoA batches of `native<float>` width so vector width scales automatically.
- Benchmarks come before kernels: each kernel lands with a scalar reference, an equivalence test and a benchmark entry.

## 11. Plugin-format adapters

Adapters are the only place where SDK headers appear. Each adapter is a translation layer between host concepts and `processor::Instance`, plus packaging.

| Keel concept | CLAP | VST3 | AU (v2) | Standalone |
|---|---|---|---|---|
| Identity, categories | plugin descriptor | class info | component description | app metadata |
| Buses, layouts, activation | audio ports, port configs, surround and ambisonic extensions, port activation | bus arrangements proposed by the host and accepted or countered, bus activation | element stream formats, channel layouts, a finite supported-channel list; inputs pulled through host render callbacks, outputs possibly in unit-owned buffers | device channels |
| Sample format, block bounds | 32/64-bit buffers, minimum and maximum frames at activation | symbolic sample size at setup, maximum block size | Float32, maximum frames property | device format |
| Sample-accurate automation | parameter value events | per-block parameter change queues | scheduled (immediate or ramped) parameter events and offset parameter sets | internal |
| Parameter modulation | parameter modulation events (plain-domain deltas, per note addressable) | not expressible; internal only | not expressible; internal only | internal |
| Parameter flush without audio | parameter flush | process call with zero frames | property sets | internal |
| Bypass | bypass-flagged parameter | bypass-flagged parameter (sample-accurate) | bypass property (main thread, routed through the inbox) | internal |
| Notes, note identity, per-note expression | note events + note expression | note events with note ids + note expression interface (different value ranges, converted by the codec) | MIDI 1.0 or UMP event lists (no note identity; per-note controllers by key and channel) | MIDI devices |
| MPE and MIDI CC | MIDI dialect on note ports | MIDI-mapping interface: hidden per-channel parameters for controllers, pitch bend and aftertouch, re-synthesised into per-note expression by the adapter | MIDI events | MIDI devices |
| Event output | note-out ports | note and legacy MIDI CC output events | MIDI output callback | MIDI devices |
| Transport | transport event, steady time | process context, prefetch and realtime mode flags | host callbacks | internal clock |
| Latency, tail | latency and tail extensions | latency and tail queries | properties | internal |
| Plugin → host requests | restart, process, flush, parameter rescan, state dirty, callback, resize | restart-component flags, set-dirty, frame resize | property-change notifications | direct |
| State and context | state extension with state contexts | component and controller streams with stream attributes | class-info dictionary and its from-document variant | files |
| UI embedding | GUI extension with parent handle | plug view with parent handle | Cocoa view factory (Objective-C++, class names unique per product binary) | own window |
| Threading contract | main/audio thread rules, thread-check, thread-pool | no explicit checks; UI thread separation | render thread + main thread; workgroup through the render-context observer | own |
| Offline render | render extension | process mode | offline property | internal |
| Validation | CLAP validator | VST3 validator | `auval` | Keel validator host |

Rules: the internal model is designed to the union of these columns (CLAP's is the widest); anything a format cannot express is emulated inside the adapter, never leaked into product code. Adapters are separate static libraries linked only into the corresponding bundle target. The VST3 SDK (MIT since 3.8) is vendored under `third_party/` and compiled only by `formats/vst3`; CLAP headers likewise; AU uses macOS SDK headers only.

Two adapters differ structurally from the push-and-view model of §6. **AU (v2)** rendering is pull-based: inside its own render call the unit pulls each input element through the host's render callback or connection, and hosts may hand over output buffer lists without memory; `Configure` therefore pre-allocates per-bus buffers and the AU adapter copies at the edge instead of viewing host memory. Cocoa view classes are process-global, so the build generates unique Objective-C class names per product binary. **VST3** hosts without note-expression support deliver MPE as per-channel pitch-bend and aftertouch parameter changes through the MIDI-mapping interface; the adapter exposes those hidden parameters, re-synthesises per-note expression from them, and converts note-expression value ranges (tuning, volume) in the codec, all conformance-tested against the CLAP path.

First adapter: **CLAP** (ADR-0010). Reasons: C ABI and header-only usage; the threading contract matches Keel's; note identity, per-note and parameter modulation map one-to-one; a validator exists for CI; designing to the widest model first prevents VST3-specific compromises in the core. VST3 follows immediately because of market reach; AU third.

## 12. Devices and standalone

`devices` creates the realtime threads for standalone use, converts native device formats (interleaved integer or float) to planar float views at the edge and hands blocks to `formats/standalone`, which is an adapter like any other. Implemented in M7 for Windows (WASAPI shared and exclusive, WinMM MIDI) with a null backend for tests and headless runs; design, decisions and measurements in docs/DEVICES.md. Device capabilities (rates, sizes, exclusive mode, channel maps) are enumerated off-thread; changes rebuild the stream and re-`configure` the instance. Priority and scheduling per platform: MMCSS "Pro Audio" on Windows; time-constraint policy on macOS with the device's audio workgroup for DSP workers; SCHED_FIFO on Linux, with the executor falling back to serial execution when realtime scheduling is unavailable.

## 13. UI (summary of ADR-0011)

Own retained element tree, own display-list `Painter`, own GPU renderer with platform backends, text through FreeType/HarfBuzz behind interfaces, accessibility from a semantic tree, hot-reloadable layout and theme files. The UI talks to processors only through `processor::ControlBridge` and typed `Feeds`; it may run `dsp` algorithms on the UI thread (analyzer FFTs) and bind to the declared control-side facets of `mod` and `graph`; it never touches instances, plans or engines. If the in-house renderer misses the quality bar at the M6 gate, a Skia backend can be dropped behind the same `Painter` without touching widgets (the interface is designed for that from the start).

## 14. Engines: design sketches

- **Voices**: state lives in `VoiceBatch<W>` arrays (phase, increment, envelope stage, filter state…) so one `simd::Vec` operation advances W voices. Note events write into lanes; inactive lanes are masked. Voices needing heterogeneous graphs use per-voice `Plan`s at the cost of batching.
- **Grains**: a grain is a row in SoA arrays; the scheduler spawns rows with a deterministic RNG keyed by (stream seed, grain ordinal) so the output is identical regardless of thread partitioning; rendering gathers from source buffers and accumulates into chunk-owned outputs (one per grain-ordinal range), summed in chunk order so the worker count never changes the membership of a partial sum. No cap other than configured pool size; the benchmark suite reports achievable counts per CPU.
- **Spectral**: frame-based pipeline with hop-aligned blocks; FFT plans cached per size and shared read-only; per-channel frames processed in parallel; latency reported as window minus hop.
- **Convolution**: partition sizes grow geometrically; the head partition runs on the audio thread, the tail partitions on RT workers a block ahead within the generation they were scheduled in, with deterministic ordering of the sums.

## 15. State, presets and migration (summary of ADR-0014)

State is a `state::Tree` of `state::Value`s with a `Schema{moduleId, version}`. Parameters are stored by string id with plain values and units; product state adds custom sections. Binary encoding (`state::binary::encode/decode`) for host chunks, JSON (`state::json::encode/decode`) for presets and diagnostics. Loading an older version runs the migration chain registered in `state::Migrations`; a stored version newer than the build knows is refused with `VersionTooNew`, and the product decides what to do. All loaders are bounded, validated and fuzzed.

A schema version changes how state is read, never how it sounds. How it sounds is the engine version (ADR-0054). A product that ships a sound-changing fix declares `Spec::engine`. The Instance stores the version with every state it saves, and every load, a preset's included, plays the state on that version. The model is told with the state it loads, so the switch lands at one block boundary.

## 16. Errors, determinism, security

- No exceptions and no RTTI across the framework (ADR-0015); `Result<T, Error>` with error codes and a non-RT message; RT paths return codes only.
- Determinism: same inputs, configuration and dispatch target ⇒ bit-identical output; thread count never changes output (chunk-owned accumulation reduced in chunk order); block-partition independence is a separate, tested guarantee with declared exceptions (RS-12b); no wall-clock dependence in processing; random sources are seeded and counter-based.
- Security: every parser (state, JSON, MIDI, UMP, audio files, images, layout files) is bounds-checked, size-limited and has a fuzz target; sanitizers run locally (the AddressSanitizer leg; CI has never run); drag-and-drop paths and preset files are untrusted.

## 17. Repository structure and build rules

```
keel/                        repository root (name provisional)
├── CMakeLists.txt           top-level; options KEEL_BUILD_{TESTS,BENCHMARKS,EXAMPLES,UI}, KEEL_X86_BASELINE, KEEL_SIMD_TARGETS
├── CMakePresets.json        win-msvc, win-clangcl, mac, linux-gcc, linux-clang × Debug/Guarded/RelWithDebInfo/Release + sanitizer presets
├── cmake/                   keel_add_module(), keel_add_simd_kernels(), packaging, signing hooks (keel_add_clap_plugin()/keel_add_vst3_plugin() live in formats/clap, formats/vst3)
├── keel/                    framework modules, namespace keel::, include as <keel/…>
│   ├── base/  rt/  simd/                                  Ring 0
│   ├── audio/ events/ state/ dsp/ image/                   Ring 1
│   ├── params/ mod/ graph/ processor/ render/              Ring 2
│   ├── voices/ grains/ spectral/ conv/                     Ring 3
│   └── ui/{core,paint,gpu,text,platform,widgets,audio,bind,hotreload}   Ring 4
├── formats/  clap/ vst3/ au/ standalone/                   Ring 5 adapters and packaging
├── devices/  core/ (backends on OS APIs inside, per platform: wasapi + winmm, coreaudio + coremidi, alsa/jack/pipewire)  Ring 5
├── app/                     standalone application shell (module `app`; keel_add_standalone_app())
├── tools/                   keel CLI (Python), validator host, bench runner, embedder, exporters
├── tests/                   conformance/ fuzz/ (unit tests live in each module; golden comparisons in keel/render and the example tests; host checklists in docs/hosts/)
├── benchmarks/              baselines/ (JSON results committed per platform class) research/
├── examples/                reference_chain/ poly_synth/ spectral_freeze/ granular_sketch/ curve_shaper/ pitched_sampler/ rate_convert/ stream_sampler/ ui_demo/
├── third_party/             vendored, pinned, each with LICENSE and a manifest (version, hash, patches)
├── scripts/                 bench_compare.py, changelog.py, check_docs.py, check_layering.py, clap_pages_probe.py, clap_probe.py, embed_binary.py, odr_audit.py, port_substrate.py, sbom.py, sdk_audit.py, sdk_audit_test.py, sdk_smoke.py, validate_clap.py, validate_vst3.py, vst3_metadata_test.py
├── docs/                    ARCHITECTURE.md, REALTIME_SAFETY.md, DEPENDENCIES.md, ROADMAP.md, CODING_STANDARD.md, adr/, research/
├── STATE.md                 concise persistent project state
└── README.md
```

Each module directory contains `include/keel/<module>/`, `src/`, `tests/`, `bench/` and a `module.cmake` that declares `DEPENDS` (the allowed dependency list). `keel_add_module` turns that into a static library that links its dependencies PUBLIC (transitive headers compile, so the include check is the only guard); `scripts/check_layering.py` (ctest `keel_check_layering`) parses every `#include <keel/…>` under a module's include/ and src/ and fails on undeclared or cyclic dependencies and on a module it cannot read. Platform sources live under `src/<platform>/` and are selected by CMake.

## 18. Testing and benchmarking architecture

- Unit tests live next to the code (`<module>/tests/`) and run under the RT guard, and under AddressSanitizer on Windows (`win-clangcl-asan`). UBSan, TSan and RTSan presets and CI jobs exist for Linux and macOS and have never run (STATE.md).
- Every `processor::Model` can instantiate the processor conformance template (`tests/conformance/processor/processor_conformance.hpp`): realtime safety of `process` and `reset` under the guard, reset determinism, bit-identical output on every bus under the standard block plans with scripted automation, bypass and notes, the state round trip, session state kept out of presets and through a preset load where the model declares it, layout negotiation, and a host that processes in place rendering every bus as separate buffers do.
- Every `dsp` unit can instantiate the DSP-unit template (`tests/conformance/dsp/dsp_unit_conformance.hpp`), a fixture over the unit called statically from `KEEL_RT` helpers: realtime safety, bit-identical outputs and readings under nine block plans, reset determinism, zero-frame calls, and the in-place and non-finite behaviour the unit documents. Every graph node kind can instantiate the node template (`tests/conformance/graph/node_conformance.hpp`), which runs the kind through `graph::Runtime`: realtime safety of adoption, serial and parallel blocks and reset, bit-identical output under the block plans and for serial, 1, 2 and 4 workers, state continuity across a plan swap that keeps identities, and reset determinism (docs/REALTIME_SAFETY.md RS-9).
- Golden comparisons (`render::compare`, `render::compareWithGolden`) with a `render::Tolerance` per comparison (bit-exact, or an absolute or relative bound).
- Fuzz targets in `tests/fuzz/` for every parser and the event pipeline.
- Benchmarks use an in-house harness reporting ns/sample, percentage of the realtime budget, percentiles and allocation counts as JSON; `scripts/bench_compare.py` compares a run with the committed baselines per platform class (`keel bench --compare`, on a quiet local machine; no CI leg runs benchmarks).

## 19. Classification summary

| Class | Modules |
|---|---|
| Core (required by any product) | base, rt, simd, audio, events, state, dsp, params, processor, render |
| Standard optional | graph, mod, ui/*, devices, app |
| Advanced optional | voices, grains, spectral, conv |
| Platform-specific (inside modules) | base threads/filesystem/dynlib, ui/platform, ui/gpu backends, devices backends, formats/au (planned) |
| Plugin-format adapters | formats/clap, formats/vst3, formats/standalone; formats/au planned (M11) |
| External dependencies | see [DEPENDENCIES.md](DEPENDENCIES.md); in Rings 0–2 only `yyjson` (behind `keel/state/src/json_codec.cpp`), `stb_image` (behind `image`) and `dr_flac` (behind `audiofile`) besides the compiler and OS |

## 20. Risks and open questions

| Risk | Mitigation |
|---|---|
| In-house GPU renderer takes longer than planned | `Painter` interface fixed early; Skia backend as a fallback behind it; M6 gate measures quality and effort |
| Clang-only static verification leaves MSVC-only developers without compile-time checks | Guarded builds and conformance tests run on MSVC; CI always includes a Clang leg with `-Wfunction-effects` as error |
| Multi-target compilation ODR hazards | Namespacing rule plus link-time symbol audit; baseline-only build option to disable dispatch |
| Host thread-pool cooperation differs per format | `Executor` abstracts the worker source; serial plan always valid |
| Per-note modulation and note identity emulation in VST3/AU | Emulation in adapters with conformance tests against the CLAP behaviour |
| Determinism across thread counts constrains reductions | Fixed-order reductions; benchmark the cost |
| Scope creep in Ring 3 engines | Each engine is a separate milestone with its own benchmark gate |
| Thread-local storage in plugin bundles allocates on first access | No TLS on realtime paths; role and services travel in the token; the guard uses a thread registration table |
| A realtime worker stalls despite realtime priority | Safety over speed: its subtree is abandoned for the block, the miss is counted, its buffers are not reused until it signals completion; pools activate only with realtime scheduling |
| AUv2 pull model and unit-owned buffers | Edge copies in the AU adapter; per-bus buffers pre-allocated in `Configure`; M11 sized XL |
| VST3 MPE arrives as per-channel parameter changes | Hidden MIDI-mapping parameters in the adapter, re-synthesised per-note expression, parity tests against CLAP |
