# ADR-0049 — Sidechain inputs: one contract from the host to the model, enforced by the instance

Status: accepted (2026-09-17). The owner accepted the contract below and scheduled the slice (EARTHQUAKE's E11,
COLLISION's gate C3); it was agreed with both product sessions on 2026-09-16 before any code.
Amends: ADR-0010 (adapter isolation) and the processor contract in docs/PLUGIN_FORMATS.md.

## Context

Two products need a sidechain, and agreed to have the framework build it once (docs/collision-architecture.md,
commit 38c78a9):

- **COLLISION** is an effect: the bass on the main bus, the kick on a sidechain summed to mono. It may change only
  the bass, and its analysis modes add up to 50 ms of lookahead.
- **EARTHQUAKE** is an instrument whose only audio input would be the sidechain (its E11), also summed to mono, with
  no lookahead or 1 to 10 ms of it.

Both assume the sidechain arrives frame-aligned with the main path in the same block, and neither asks the offline
renderer to simulate a host's delay compensation. Their proposed scope: `inputs.sidechain` in render scenarios;
CLAP and VST3 adapter tests with the sidechain present and absent; one contract for a disconnected sidechain, which
they suggested should be `active = false` with an empty view on every path; a CLAP port name; standalone routing
optional.

**What exists.** A survey of `main` at 0db05f7 found:
- `BusKind::Sidechain` and `BusSpec::optional` exist, but nothing in the tree declares an aux, sidechain or
  optional bus, and no test processes one.
- `Block::inputs` documents "inactive ones with empty views", and nothing enforces it. A sidechain the host does
  not feed reaches a model in three different ways:
  1. **Inactive and empty** (`active = false`, no channels): CLAP when a host nulls the buffer pointers, and VST3 when
     a host omits a trailing bus.
  2. **Active silence** (`active = true`, zeroed full-width buffers): a compliant CLAP host, a VST3 host passing zero
     buffers, `render()` and `processor::testing::Host`.
  3. **Flagged silence** (full-width zeros, every channel constant, `active = !optional`): the standalone host.
- **Defects along the way:**
  - The VST3 adapter checks the channel-buffer array but not the sample pointers, which the interface allows to be
    null on an inactive bus, and in 64-bit mode it dereferences them itself.
  - A scenario's `inputs` object silently ignores every key except `main`.
  - `render::HostSimulator` documents bus activation that it never exercises.
  - `graph::PlanModel` slices input views to the block length, and an empty view fails that expectation.
  - A modulation follower that is not fed keeps its level.

**What the formats say.**
- **CLAP 1.2.10.** Only the main port carries a flag; a sidechain is a non-main port known by its name and type.
  Buffers must be provided for every port, and a deactivated port receives zeros with its constant mask set
  (`ext/audio-ports-activation.h`). Activation is an extension: ports start active and the state is not saved.
- **VST3 3.8.1.** `kAux` is the sidechain bus type. Buses start inactive, `kDefaultActive` is only a wish, and
  `activateBus` runs on the UI thread. The host always supplies the channel-buffer array, but the sample pointers of
  an inactive bus may be null, and a host may supply fewer buses when the last ones are inactive.
- **Neither format reports routing.** To the plug-in, an unconnected sidechain and a connected one carrying silence
  look the same. So `active` can only mean *the host has activated the bus*, never *something is connected*.

## Options

The decision has two parts: how an inactive input looks to a model, and where that rule is enforced.

**How an inactive input looks**

- **A. An empty view.** `active = false` with zero channels: the products' proposal and today's documentation.
  - Every model that reads a sidechain has to branch on its width.
  - `graph::PlanModel`, and any code that slices views, needs a silence substitute.
  - A follower fed from the sidechain freezes.
- **B (recommended). Silence at the configured width.** `active = false`, with a read-only view of the configured
  channel count onto a zero buffer the framework owns, and every constant-mask bit set.
  - A model that only processes the sidechain gets silence and needs no branch; a model that must know checks
    `active`.
  - Graph plans and followers work unchanged.
  - It mirrors CLAP's own rule for deactivated ports.
  - Cost: one zero buffer per instance, sized when the instance is configured.
- **C. Omit the bus.** `Block::inputs` holds active buses only. Rejected: bus indices would move with activation,
  and the Spec's bus order is the identity every product and test relies on.

**Where the rule is enforced**

- **1. In each adapter and host.** CLAP, VST3, standalone, render and the test host would carry five implementations
  of one rule, tested separately, and every new host path must remember it.
- **2 (recommended). Once, in `processor::Instance::process`.** Adapters and hosts report what they know: the
  activation state they track, and the host's pointers, channel counts and masks. The instance normalises before
  the model runs. The model can rely on the contract whatever the host did, and one set of tests covers every path.

## Decision

B and 2, with these rules.

1. **What `active` reports.** `InputBus::active` is the bus's activation state, `Configure::buses[i].active`, fixed
   between activate and deactivate. Activation changes only while deactivated: CLAP's
   `can_activate_while_processing` answers false, and VST3 applies `activateBus` at the next `setActive(true)`, as it
   does today. Block-plan independence is untouched.
2. **What an inactive bus carries.** Its view has the configured channel count, over zeros, with every constant-mask
   bit set; it is never null and never narrower than its layout. The same holds for the channels of an active bus
   whose host left channel pointers null or supplied fewer channels: the missing channels are zeros, marked
   constant. Rules 1 and 2 apply to optional and required buses alike. `optional` decides only the default
   activation a format advertises (VST3 `kDefaultActive`, the CLAP activation extension). A required sidechain that
   a host leaves inactive, as Live does until a source is chosen, still arrives as silence. The constant mask is
   exact for silence the instance supplies. For audio the host supplies it is the host's mask, passed through (CLAP
   calls it a hint).
3. **Timing.** A sidechain is delivered frame-aligned with the main input of the same block. Delay compensation is
   the host's job, and `render()` does not simulate it. A model with lookahead reports its latency through the
   existing latency path.
4. **Spec rules.** `Spec::isValid` enforces what the formats require: at most one main bus per direction, placed
   first in its direction; `Sidechain` on inputs only; `optional` on non-main buses only.
5. **Format mapping.**
   - **CLAP:** the port's name comes from `BusSpec::name`, it carries no main flag, and the adapter implements
     `clap.audio-ports-activation` for optional ports.
   - **VST3:** `Sidechain` maps to `kAux`, flagged `kDefaultActive` unless optional, and `process` takes activation
     from `busActive_`.
   - **Standalone:** an optional input with no device channels is reported inactive; rule 2 supplies its silence.
   - **`render()`:** one file per input bus by kind (`inputs.main`, `inputs.sidechain`), unknown input names refused,
     and an input's activation can be toggled at a reconfiguration in the timeline. A sidechain file shorter than the
     render is padded with zeros, and a longer one is trimmed. A sample rate other than the render's is refused, and
     so is a channel count that is none of the bus's supported layouts.
6. **What products are told.** `active == false` means the host has not activated the input; `active == true` with
   silence may mean nothing is routed to it. Neither is an error, and both carry silence.
7. **Non-finite samples.** The instance does not sanitise input audio, the sidechain included. A model that reads a
   sidechain must survive non-finite samples and recover from them; a filter or tracker whose state one NaN would
   poison resets that state. The conformance template tests NaN and infinity on the sidechain.

## Test plan

These are the slice's gates, taken from COLLISION's C3 and EARTHQUAKE's E11.

- **processor**
  - The normalisation in instance tests: inactive buses, null channel pointers, fewer channels, masks.
  - The `Spec::isValid` rules.
  - A sidechain conformance template: block-partition independence with a live sidechain, an inactive sidechain,
    and NaN and infinity on the sidechain.
- **CLAP adapter**, with a sidechain probe model: port info (name, no main flag, port type), the activation
  extension, a deactivated port with zero buffers, null pointers, zero channels, 64-bit buffers.
- **VST3 adapter:** bus info (kAux and its flags); `activateBus(false)` reaching the model as inactive; one input
  bus supplied instead of two; null sample pointers (no crash, silence); arrangements.
- **render**
  - A scenario with `inputs.sidechain` renders bit-identically under every block plan.
  - An unknown input name is refused.
  - An activation toggle at a reconfiguration.
  - `keel-render --validate` feeds the sidechain too.
- **standalone:** an optional sidechain without device channels follows rule 2. Routing device channels to a
  sidechain is not part of the first slice.
- **graph:** a plan model with an inactive input runs.
- **Real hosts** (EARTHQUAKE's review, 2026-09-16), run once a plug-in declares a sidechain, with Ableton Live 12
  first:
  - An instrument whose only audio input is an optional sidechain is still listed among instruments, and the host
    offers it a sidechain source.
  - Setting and clearing the sidechain source while the transport runs: record whether and when the model sees
    `active` change. A major host that activates the bus without a setActive cycle meets rule 1's "Revisit when"
    below.
  - (COLLISION's review) Sidechain alignment, measured rather than heard. Place an impulse on the main input and one
    on the sidechain at the same timeline position, with the plug-in reporting nonzero latency, and read their offset
    from the output. This checks the host's delay compensation on the sidechain path, which COLLISION's
    onset-aligned mode depends on.

## Consequences

- **For models and products.** Models get one contract, and products need no per-host code. The documentation of
  `Block`, `Configure` and docs/PLUGIN_FORMATS.md changes from "empty views" to "silent views". No model depends on
  the old wording, because none reads `active` today.
- **Cost.** The instance does a little work per input bus per block: a flag check and pointer set-up, with no copies
  unless the host left channels out.
- **Fixed ahead of the slice.** The VST3 null-sample-pointer path is reachable today by a host that deactivates an
  effect's main input, so it is fixed separately with its own test.
- **Outside this ADR, latency plumbing.** A model that changes its latency when its mode changes, reported to the host
  with a restart request. Both products change latency only on a mode change, never while processing (COLLISION's
  review), so no latency change while processing is needed. **COLLISION withdrew this ask on 2026-09-17**: EXP-C005
  measured lookahead and it earned no mode, so the product's latency table collapsed to zero
  (docs/collision-architecture.md §5, main `5bf032c`), and neither "latency plumbing from a model to `HostLink`" nor
  "CLAP `latency.changed` only during activate" is to be scheduled for it. EARTHQUAKE may still want them; a later
  experiment that re-opens the question adds a mode rather than a redesign, because rule 1 already requires a restart
  for a latency change. The real-host sidechain checks are in
  docs/hosts/ableton-live-12-windows.md (S1 to S3).
- **Agreement.** EARTHQUAKE and COLLISION accepted rules 1 to 7 on 2026-09-16; COLLISION withdrew its empty-view
  proposal. Scheduling the slice stays the owner's decision.

## Revisit when

- A format starts reporting routing, so a plug-in can tell whether its sidechain is connected.
- A product needs activation changes while processing, or a major host activates a sidechain bus while
  processing without a setActive cycle (the real-host checks above).
- A product needs more than one sidechain, or a sidechain output.
