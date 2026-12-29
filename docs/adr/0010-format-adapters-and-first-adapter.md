# ADR-0010: Isolated format adapters; CLAP first, VST3 second, AU third

Status: Accepted (2026-09-03)

## Context

R-FMT-01/02 and R-HOST-01: products must be format-unaware; one project produces every bundle. The brief asks for the first adapter to be chosen between CLAP and VST3 on architectural simplicity and practical value, and explained before implementation.

## Options for the adapter architecture

- **A. Products implement format interfaces directly with helpers.** Leaks formats into products (W-09).
- **B. A Keel-owned hosting contract (`processor::Instance`) with one adapter per format that translates host concepts and owns SDK usage, bundle layout and packaging.**
- **C. Third-party wrapper libraries between formats.** Introduces foreign class structure into shipped code; acceptable only as a test tool.

Decision: B. Adapters implement format interfaces directly against the vendored headers (CLAP headers, MIT VST3 SDK interfaces, Apple AudioToolbox) without SDK convenience classes, so the SDK build footprint stays minimal and no foreign class structure enters our code.

## Options for the first adapter

- **A. CLAP first.** C ABI, header-only; explicit main/audio thread contract that matches REALTIME_SAFETY.md; note identity, per-note expression and parameter modulation map one-to-one to ADR-0006/0007; extensions for latency, tail, render mode, thread-check, thread-pool, voice info, remote controls, state contexts; a validator for CI; a wrapper exists for early testing in VST3/AU hosts.
- **B. VST3 first.** Largest host reach; component/controller split and MIDI-CC-to-parameter mapping require emulation decisions that would otherwise shape the core; heavier SDK build.
- **C. Both at once.** Doubles the surface before the core is proven.

## Decision

CLAP first (M5), VST3 second (M8), AU third (M11), standalone alongside devices (M7). Rationale: designing the internal model against the widest format and then adapting down prevents VST3-specific compromises in the core; the C ABI and validator minimise integration risk for the first end-to-end proof. The MIT relicensing of the VST3 SDK removed the licensing argument but not the architectural one. Anything a format cannot express is emulated inside its adapter with conformance tests against the CLAP behaviour. Two structural differences are designed in from the start: AUv2 rendering is pull-based with possibly unit-owned output buffers, so the AU adapter copies at the edge and `Configure` pre-allocates per-bus buffers; VST3 hosts without note-expression support deliver MPE as per-channel parameter changes through the MIDI-mapping interface, so the VST3 adapter exposes hidden controller parameters and re-synthesises per-note expression. Every adapter implements `processor::HostLink` (restart, latency and tail changes, parameter rescan, state dirty, main-thread callback, resize) and `flush`.

## Consequences

- Early products are testable only in CLAP hosts (or through the test-only wrapper) until M8.
- Adapter parity tests through `render::HostSimulator` become part of the definition of done for every adapter.
- AAX, LV2 and AUv3 fit the same boundary later.

## Revisit when

A commercial deadline requires VST3 before the core is complete; in that case M8 moves ahead of M6 but never ahead of M4.

## Implementation notes (M5, 2026-09-04)

- Format-neutral half first: `processor::ControlBridge` (editor and remote-control edits with gestures and generations, the outbound edit queue an adapter drains in order, snapshot polling that reports host automation to listeners, dirty-state reporting once per dirty period and `markClean()` after a save), `processor::Feeds` (typed latest-wins mailboxes: meters, voices, modulation, deadlines; models publish through `Block::feeds`, adapters publish deadline statistics, editors read through `Instance::feeds()`), `Instance::saveBytes/loadBytes` (the binary state envelope hosts store; JSON presets accepted on load), and the Keel validator host as `keel-render --validate <model>`.
- CLAP binding (`formats/clap`, headers 1.2.10 vendored under `third_party/clap`): `KEEL_CLAP_PLUGIN(Model)` defines the exported `clap_entry` from a constant-initialised entry whose factory advertises one descriptor built from the Spec; `Plugin` owns the Instance, a realtime thread context and the event streams, implements `clap.params`, `clap.state`, `clap.state-context/2`, `clap.latency`, `clap.tail`, `clap.render`, `clap.audio-ports` and `clap.note-ports`, translates events both ways, and routes `HostLink` to the host's extensions. `keel_add_clap_plugin()` generates the entry translation unit so product code never sees the headers. docs/PLUGIN_FORMATS.md carries the mapping table and the limits of this version.
- Validation: the in-process fake host (8 suites, 0 realtime violations), `keel-render --validate`, and free-audio's clap-validator 0.4.1 on the built bundle (31 passed, 0 failed, 13 skipped for features the reference chain or this adapter version does not have). The validator found one contract gap the fake host had not: `params.flush` on a never-activated plugin must apply host values, so `ValueStore::setFromHost` stores a host value outside the pipeline and the adapter uses it until the instance is configured.
- GUI (M6d, 2026-09-04): `clap.gui` hosts a `ui::Editor` in an embedded Win32 child window (fixed size, sizes in physical pixels at the parent's DPI, `set_scale` declined, a 30 Hz timer polls the instance); a bundle opts in with `EDITOR`/`EDITOR_HEADER` on `keel_add_clap_plugin`, which expands `KEEL_CLAP_PLUGIN_WITH_EDITOR`. The adapter is built without any UI dependency when `KEEL_BUILD_UI` is off.

## Implementation notes (M8, 2026-09-04)

- VST3 binding (`formats/vst3`, `pluginterfaces` 3.8.1 vendored under `third_party/vst3`, MIT): one object per instance implements `IComponent`, `IAudioProcessor`, `IProcessContextRequirements`, `IEditController`/`2`, `IMidiMapping`, `INoteExpressionController`, `INoteExpressionPhysicalUIMapping` and `IUnitInfo`; the factory (`IPluginFactory3`) advertises one class whose id derives from the Spec id text. `KEEL_VST3_PLUGIN(Model)` exports `GetPluginFactory` and the module entries; `keel_add_vst3_plugin()` writes the bundle folder. The MPE emulation the ADR anticipated is in place: hidden per-channel controller parameters through `IMidiMapping`, re-synthesised into per-note tuning and pressure for the notes on that channel, alongside note expression events with the value-range conversions in the adapter. docs/PLUGIN_FORMATS.md §5 has the mapping table and the limits.
- Validation: the in-process fake host (10 suites, 0 realtime violations) and the SDK's validator built from the full SDK under the tools directory (47 passed, 0 failed on the reference chain). No gap surfaced beyond the tests' own expectations: the order of translation had to be events before parameter queues so that controller changes can address notes starting in the same block.

