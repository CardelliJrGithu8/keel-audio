# ADR-0007: Multi-stage parameter pipeline with per-block lanes

Status: Accepted (2026-09-03)

## Context

R-PARAM-01…05 require declarative parameters, sample-accurate automation, clean separation of base value, host automation, modulation and smoothing, and host exposure. Hosts deliver automation as timestamped points per block; UIs edit base values; modulation engines add continuous offsets, some per voice.

## Options

- **A. One value per parameter; host automation overwrites it; smoothing inside each product.** Simple; cannot display base-with-modulation, loses sample accuracy, repeats smoothing logic everywhere.
- **B. Explicit pipeline: one authoritative value per parameter (written last-wins by UI edits, preset loads and host value events), sample-accurate host trajectories inside the block, a smoother, internal modulation before mapping and host modulation after mapping in the plain domain, clamp → final; delivered per block as `Lane`s (constant, breakpoint segments or per-sample buffers) with segment iteration helpers.**
- **C. Parameters as raw events; products interpret everything.** Flexible; every product re-implements the pipeline differently.

## Decision

Option B (ARCHITECTURE.md §7).

- `params::Spec` is a `constexpr` descriptor: string id hashed to a 32-bit `ParamId` with collision checks at build/test time, kind, range, mapping, unit, default, flags (including per-note-addressable scopes and the bypass flag), group.
- There is one authoritative plain-domain value per parameter. No format has an "automation ended" event, so host value events (automation or host-side user edits) write that value last-wins, rendered sample-accurately inside the block through `AutomationInbox` (as built, on the control grid: see the amendment of 2026-09-30); UI edits and preset loads write it from Control. Presets and host state store values without modulation, and `save` always agrees with the host.
- The pipeline smooths discontinuous changes with a per-parameter policy, applies internal modulation (normalised domain by default, plain-domain opt-in) before mapping, applies host modulation (plain-domain deltas, CLAP semantics) after mapping, clamps and emits a `Lane`. Parameters flagged per-note-addressable carry per-voice override lanes.
- Control-rate evaluation runs on a fixed interval aligned to the absolute sample position, never once per host block.
- Products iterate segments: the framework splits the block at value breakpoints and events so product code processes runs with constant or linearly ramped values.
- Per-voice lanes are computed in SoA batches by the modulation engine into `params::ModulationInput` (see ARCHITECTURE.md §4 `mod` and §14).
- Edit protocol (amended 2026-09-30, below): each parameter carries an edit generation; while a UI gesture is active or host echoes are pending, host values for that parameter are ignored, afterwards host values overwrite the value; gesture-ends pending at deactivation are emitted in `flush`; the CLAP adapter emits events from `process`/`flush` and requests a flush through `HostLink` when idle, the VST3 adapter reports edits on the control thread with the host authoritative, the AU adapter notifies listeners; edits from internal MIDI mapping are flagged do-not-record.

## Implementation notes (2026-09-04, `keel/params`)

- Evaluation rule (for smoothed parameters, superseded by the amendment of 2026-09-30 below): control ticks lie on the absolute grid `k · controlInterval`. At a tick, host points with a frame at or before the tick apply, the modulation engine fills `ModulationInput`, then the smoother steps once: the lane value *at* the tick is the stepped value (an unsmoothed parameter lands exactly at the tick) and a prediction of the next tick's value gives the linear ramp for the interval. Modulation is held per interval. A block that starts inside an interval continues the previous tick's ramp with its nominal geometry, so rendered streams are bit-identical for every block plan, unaligned events included (tested).
- Host modulation is a plain delta applied after mapping and kept until the host changes it; internal modulation sums normalized (plain for `ModulatePlain` parameters) before mapping.
- Per-note points fill override slots; `noteLane` returns a block-constant lane until per-voice SoA batches arrive with `mod`/`voices` (superseded by the amendment of 2026-09-30 below: per-note lanes are evaluated at ticks).
- Echo rule (never wired, and replaced by the amendment of 2026-09-30 below): after the adapter reports a value to the host (`expectEcho`), the next host value for that parameter is treated as the echo and ignored; a host that never echoes is forgotten after `echoTimeoutBlocks`.
- Inactive parameters cost nothing per tick and one atomic load per block for the Control publication check; a parameter is active while it smooths, receives points or modulation, and for the block after.

## Amendment (2026-09-30): a smoothed lane never steps

Found by the parameter-path review of 2026-09-30 (`Desktop\Claude Projects\Keel\Reviews\2026-09-30 parameter pipeline`,
its critic's K1 and K7) and reproduced on the real `Pipeline` by `keel/params/tests/catch/pipeline_test.cpp`.

- **What was wrong.** Putting the stepped value *at* the tick made every change of target a step in one frame,
  because the run before the tick was heading for a prediction made with the old target. For Exponential the step
  was (1 − pole) of the change, the pole being per tick: 0.142 of it for the default 20 ms at 48 kHz and interval 32
  (0.459 at 5 ms, 0.954 at 1 ms), against 0.0048 for a smoother running per sample; for Linear and Slew one tick's
  share. Host modulation and internal modulation, held per interval, stepped by their whole change. A declared
  smoothing policy therefore did not make a lane click-free. Measured with the old rule put back: a host point
  stepped an Exponential 20 ms lane by 0.10673 of a 0.75 change, a +0.5 host modulation by 0.5.
- **The rule now.** At a tick the smoother steps exactly as before, and the tick's value is the stepped value with the
  tick's modulation and host modulation applied. An unsmoothed parameter (`Smoothing::None`, or any stepped mapping)
  lands on it at the tick and holds it for the interval, as before. A smoothed parameter's run starts where its lane
  is - the end of the previous tick's run when the tick follows it, and otherwise the lane's last value (an inactive
  parameter's constant, or where an active one stopped when the host's positions jumped or repeated) - and reaches
  the tick's value at the next tick. Its lane is the linear interpolation of the tick values, one interval behind them, so no change
  of target, host point or modulation steps it: the largest one-frame change after a retarget is (1 − pole) of the
  change over one interval, which is at most that of a smoother running per sample with the same 99 % time
  (0.00334 against a bound of 0.00395 for a 0.75 step at 20 ms; 0.00078 for Linear 20 ms, exactly the per-sample
  ramp; a +0.5 host modulation 0.5 / 32). Modulation of a smoothed parameter is interpolated across the interval
  like its value, and is not run through the parameter's smoothing time, which is chosen for jumps and would lag a
  host's LFO by that time.
- **What it costs.** One interval of latency (0.67 ms at 48 kHz and interval 32). Each smoothing time is now met
  exactly, measured from the tick that applied the change; before, the lane got there one interval early by
  stepping the first tick's share in at once (`docs/DSP_DESIGN.md` §1, the reference chain's gain ramp). Output
  moved for every smoothed parameter, so any render that recorded the old step moves with it.
- **What did not change.** Everything is still a function of absolute tick positions and of what is held at the
  ticks, so streams stay bit-identical under every block plan (the RS-12b tests pass unchanged). Unsmoothed lanes,
  stepped mappings, host points' tick quantisation and the cost of inactive parameters are as they were.
- **A trap the products found.** The review's variant started a run from the inactive constant whenever a tick did not
  follow the previous one. That constant is stale while a parameter is active, and EARTHQUAKE's tests render every
  block at position 256, so each block restarted its 20 ms parameters from their old values and they never settled:
  its unprotected worst-case peak fell from 1.7003 to 0.8947 and three of its test cases failed. Starting from the lane's last
  value restores 1.7003 exactly; `Pipeline continues a smoothed lane from where it was when the host's block positions
  repeat or jump` holds it (0.75 one-frame steps with the variant put back). The fallback that held frames before a
  jumped block's first tick had the same stale constant before this amendment, and now holds the last value too.
- **And a long exponential settles** (the review's K8). Single precision cannot take a step under half an ulp of the
  value, and from about 0.1 s at interval 32 the exponential stalled above its settle limit for good (residuals
  1.9e-6 at 0.2 s, 9.7e-6 at 1 s, 5.8e-4 at 60 s), so such a parameter never went inactive and its lane never went
  back to Constant. `dsp::ExpSmoother` now moves one ulp when a step would round away (`smoother.hpp`); it settles
  within three times its 99 % time, the bound the 1e-6 settle limit sets for a full-range step.

## Amendment (2026-09-30): edits reach the host as state, and a VST3 host's echoes are recognised by value

The same review's K2 and K3, and its RS-2 finding on the drain, each reproduced by a test that failed first.

- **Control to adapter.** The edits waited in a 256-event queue that dropped the newest when full, and nothing read
  the count to resynchronise: one action that bracketed more than 85 parameters between two drains lost GestureEnds
  (the host's touch left open) and final values (its display and automation left stale), and the CLAP sink discarded
  `try_push` refusals the same way. The drain also popped until the queue was empty, so an editor that kept pace held
  the consumer - the audio thread in CLAP - for as long as it edited. Now `ValueStore` keeps one slot per parameter
  (the latest value and its generation, do-not-record, gestures begun and ended) and a bitmap of the parameters that
  have something waiting; `drainEdits` reports, per parameter, a GestureBegin not yet reported, the latest Value, and
  a GestureEnd once every gesture on it has closed, so every End matches a Begin the host was told. Values set between
  two drains arrive as the last of them - hosts record at most one point per drain anyway - and gestures opened and
  closed between two drains as one Begin/End pair. A sink may refuse an event; the rest of that parameter waits for
  the next drain and the refusal is counted (RS-13). A drain is bounded by the table: kMaxParams / 64 word exchanges
  and at most three events per parameter. Measured with the same tests on the code before and after: 100 parameters
  bracketed between two drains delivered 256 of 300 events, left one gesture open and 15 final values unreported, and
  now deliver all 300; a sink refusing every other event left all 100 parameters wrong, and now everything arrives
  within ten drains with each refusal counted; an editor setting values without pause against a drain every
  1.333 ms made one drain take 313 events and 374 of 375 drains exceed the bound, and now no drain takes more than
  one. `rt::Inbox::drain` is bounded the same way, at what was pending on entry, before it gains a realtime consumer:
  a producer that kept pace made one drain of a 64-item lane take 626 items, and now none takes more than 64.
- **The echo rule.** Generations ordered nothing on the audio side: `Pipeline::expectEcho` ignored its generation and
  no adapter called it, so in VST3 every editor edit reached the audio thread twice - through the value store, then
  as the host's echo of `performEdit` - and a late echo reverted a newer edit until its own echo came. A count of
  expected echoes cannot tell an echo from automation arriving meanwhile, and gesture suppression swallowed echoes
  without counting them. The echo is VST3's alone (a CLAP host does not send a plug-in's own values back), so the rule
  lives in the VST3 adapter (`formats/vst3/src/echo_filter.hpp`, docs/PLUGIN_FORMATS.md): echoes are matched by
  value, against the values reported and not yet echoed, before any gesture check; a value never reported is the
  host's own and applies. `Pipeline::expectEcho` now does nothing, `echoPending` is always false and
  `PipelineConfig::echoTimeoutBlocks` is ignored. They are stable API, so they stay deprecated until 0.2
  (docs/SDK.md §5), as do the queue's `ValueStore::popEdit`, which hands over what `drainEdits` would, one event at
  a time, the queue capacity, and `droppedEdits`, which is always 0 now.

## Amendment (2026-09-30): what "sample-accurate" means here, and per-note lanes

The same review's K6 and K12.

- **Host points are control-grid accurate, not sample-accurate** (K6). The Decision above says host value events are
  "rendered sample-accurately inside the block"; as built since 2026-09-04 a point lands at the first tick at or after
  its frame - at most `controlInterval - 1` frames late, exact only at interval 1 - and is a target for the parameter's
  smoothing, like an editor's jump. That sentence is corrected by this one. Measured on a VST3-style ramp of 0 to 1 over
  a second (a point at the first and the last frame of each 512-frame block), at 48 kHz and interval 32: unsmoothed,
  within 1.06 % of the range and the midpoint 1.3 ms late; Linear 20 ms within 2.0 % and 20.0 ms late; Exponential
  20 ms within 1.17 % and 10.8 ms late; never ahead of the ramp; identical under every block plan
  (`Pipeline follows a host's automation ramp on the control grid, with the lag its smoothing sets`).
  Following a host's ramp between its points instead - the review's candidate mode - cannot keep the block-plan
  guarantee: at a tick it needs the ramp's next point, which arrives with a later block when the host cuts the stream
  there and with the same block when it does not. Keel keeps the guarantee and states the lag; a product that needs
  host curves followed closely declares a short smoothing time, or none, for that parameter.
- **Per-note lanes are the same under every block plan** (K12). `noteLane` returned one value for the whole block,
  built from the override after every point of the block, and a per-note point after a block's last tick applied at
  once; so what a voice heard depended on where the host cut the stream (all 8 other block plans differed from
  1024-frame blocks in `Pipeline per-note lanes are bit-identical under every block plan`), and per-note values stepped
  at block rate. The CLAP adapter advertises per-note automation and modulation for every `PerNote` parameter. Now a
  per-note point lands at a tick like a global one (a point after a block's last tick waits for the next block's
  first tick), and each override has a lane of its own, evaluated at every tick by the parameter's rule - its value or
  the parameter's stepped value, the tick's internal modulation, host modulation plus the note's - and smoothed between
  ticks as the parameter's lane is. Until a tick has evaluated it, a newly addressed note reads the parameter's lane,
  and its first tick continues from there. No block plan differs now.

## Amendment (2026-10-03): processor::Instance publishes the snapshot

Codex's review of 2026-10-02 (`Audio Framework\Reviews\2026-10-02 parameter snapshot ownership\REVIEW.txt`, from
Chaos Engine's report) and reproduced here before any change.

- **What was wrong.** Control hears what the audio side did through the store's snapshot mailbox: `ValueStore::poll`
  tells listeners about every value that changed without a Control edit. `Pipeline::publishSnapshot` filled that
  mailbox, but nothing in `Instance` called it, in `process` or in `flush`; only the offline renderer did, when
  `RenderOptions::publishSnapshots` asked, and tests did by hand. So automation that reached a plug-in only through
  its audio thread moved the store - `get()` answered the host's value - and never an editor: Chaos Engine's
  Dropdown showed family 0 while the host had set family 2. With the hand-written publication removed from the
  bridge's own automation test, `main` printed "after one block of automation to 0.25: bridge.get 0.2500, poll()
  false, listener told 0 time(s)", and an editor on `testing::Host` "the store holds 2 and 0.800; the dropdown shows
  0 and the knob 0.500; Host notifications 0 and 0". VST3's `setParamNormalized` and CLAP's flush before activation
  store host values on Control (`setFromHost`), which notifies at once, so a host that also called the controller
  hid the gap. A second symptom followed from the first: `History` keeps its shadow of each value from these
  notifications, so an undo after automation put back a value the host had already replaced.
- **The rule now.** `Instance::process` publishes once after the model and the bypass, whatever the model answers
  (Continue, Tail, Sleep or Error: the render had already applied the host's points), a zero-frame block included.
  `Instance::flush` publishes once after the model's flush, whenever the instance is configured, active or not. A
  block refused while inactive publishes nothing, nor does a flush before configure. Publication carries data only:
  no listener and no widget runs on the audio thread; Control hears it in `ValueStore::poll`, which an editor's
  timer reaches through `Editor::poll` and the CLAP adapter's main-thread callback through the bridge. The mailbox
  has one writer, the thread that renders, and the adapters already serialise `process` and `flush`.
- **What a flush publishes.** The values it applied, beside the finals and the block index of the last block: a
  flush runs no control tick and starts no block, so it has no finals of its own, and publishing does not fabricate
  them. `Snapshot::block` counts audio blocks, not publications - a flush and a zero-frame block repeat the last
  index - and `poll` goes by the mailbox's freshness, never by the index.
- **Who else publishes.** Nobody. A product's model and a generated scaffold call nothing (the scaffold's editor
  test, written with `keel new --editor`, shows its editor following automation with no such code), the adapters
  call nothing, and `RenderOptions::publishSnapshots` is deprecated and ignored (docs/SDK.md §5). A
  `params::Pipeline` used without an Instance still needs whoever renders it to publish, once after each render or
  flush, on the rendering thread (pipeline.hpp). A product that published by hand after `Instance::process` now
  publishes twice in a row: wasted work and nothing else; doing it from another thread at the same time would break
  the single-writer rule, as it always would have.
- **What it costs, measured.** Publication copies two floats per parameter twice, into the pipeline's snapshot and
  into the mailbox's slot. Before landing, both copies went from a `pushBack` per element - which MSVC, assuming the
  element's store may alias the size, reloaded the size after - to one loop over local pointers
  (`FixedVector`'s copy assignment of a trivially copyable element, and `Pipeline::publishSnapshot` itself), which
  took a publication at the table cap from about 2.35 us to about 1.0 us in Release. Measured as the difference an
  `Instance` makes with and without the two calls, both builds of `keel_processor_bench` running at the same moment
  on two performance cores and swapped every round, four rounds, MSVC Release, the canary at 1.7 ns: at the cap
  (1 023 parameters and the bypass) +1 037 ns per 32-frame block (0.16 % of its budget at 48 kHz; the framework's
  own overhead there goes from 94 ns to 1.13 us), +1 066 ns per 512-frame block and +1 003 ns per flush; for the
  three parameters of the gain model +11.5 ns per 32-frame block, +6.2 ns per 512-frame block and +8.2 ns per
  flush. The examples' and EARTHQUAKE's benchmarks, measured the same way, moved by no more than their own noise
  (within 1.5 % either way, against blocks of 4 us to 2.6 ms). A guard build allocates nothing at the cap
  (`processor_instance_publication_allocates_nothing_at_the_table_cap`), and a reader taking every snapshot the
  moment it lands does not slow the writer measurably (`params_publish_snapshot_1024_read_eagerly`).
- **What did not change.** The audio, bit for bit: every model `keel-render` hosts - EARTHQUAKE with 65 automated
  parameters and notes, High Wired Nerves, COLLISION with its sidechain, the seven examples - rendered under random
  blocks with zero-length calls and under fixed 64-frame blocks by two Release builds that differ only in the two
  calls produced identical WAV files, 20 of 20. Gesture suppression and the stale-snapshot guard in `poll` are as
  they were, and are now exercised through real automation: `keel/ui/bind/tests/host_automation_test.cpp` fails
  with the pipeline's gesture guard removed (the store took the host's 0.900 while the knob was held at 0.688) and
  with `poll`'s stale-snapshot guard removed (the dropdown went back to the block's 2 after the person chose 3).

## Amendment (2026-10-09): an unsmoothed parameter's point steps at its own frame

Chaos Engine's finding. Three independent verifiers measured it on its 0.5.0. One of them built a VST3 host on the
Steinberg SDK's hosting helpers and ran 190 cases through the shipping binary, and every case followed the rule below
(`Claude Projects\Chaos Engine\Repository\Evidence\claude-rd-2026-10-09\v050\postfix-review\`).

- **What was wrong.** K6 above put every host point on the control grid, at the first tick at or after its frame.
  - For a parameter with no smoothing, that is a step up to `controlInterval - 1` frames late.
  - A product that latches such a parameter when a note starts reads its lane at the note's own frame. So a point on
    a note's frame reached that note only when the frame was a multiple of the interval: 1 position in 32.
  - At 48 kHz, a Chaos Engine note at frame 24010 kept its old Variation: a difference of 0.085 against a peak of
    0.089. At 44.1 kHz, so did a note on beat 2 at 120 BPM (frame 22050).
- **What K6's reason covers.** Following a host's curve between points needs the next point, and that can arrive
  with a later block. A step needs no later point. Its frame is absolute, so it can land there under every block plan.
- **The rule now.** A point on a parameter that is not PerNote and has no smoothing (Smoothing::None, or a stepped
  mapping) lands at its own frame, whether it carries a value or host modulation.
  - The lane takes a run there, holding what the next tick will step it to, with the modulation of the tick before.
  - That tick then evaluates the parameter as before.
- **A flush steps it too.** A flush, or a zero-frame call, happens at a frame between blocks, so it steps such a
  parameter there, and the next block holds the new value from its first frame. That is what a host that cut its
  blocks at that frame gets from the point. The flush still publishes the last block's finals (the amendment of
  2026-10-03): only the values the next block starts from move.
  - The first gate of this change failed five suites without it, every one on a block plan with zero-frame calls:
    `keel_processor_conformance` for every subject, COLLISION's and EARTHQUAKE's conformance templates, and a
    renderer and an Instance test that pinned the grid. Even a model with no automation failed, through its bypass,
    which is unsmoothed.
- **What keeps the grid.** A smoothed parameter's points, and every point of a PerNote parameter.
  - A smoothed point is a target its smoother reaches over ticks.
  - A PerNote parameter's notes' lanes change at ticks, so a step between ticks would leave them apart from the
    parameter's lane for the rest of the interval.
- **Its limit.** A parameter's runs are fixed at `prepare()`, so at most `Pipeline::kStepsPerBlock` (32) points per
  parameter per block land at their own frames. Any beyond land at the tick, as every point did before. Past that
  limit, which points land where depends on where the host cut its blocks, as with the event stream's capacity
  (RS-12b).
- **The bypass is one.** The framework's bypass parameter is boolean, so unsmoothed, and the Instance's crossfade
  follows its lane per frame. A host's bypass toggle therefore starts the crossfade at its own frame now, up to
  `controlInterval - 1` frames earlier than before.
- **Every product, unversioned.** This follows ADR-0054's assumption of 2026-10-07: a framework defect fix applies
  to every engine version a product plays. A product whose voices start at the first tick at or after a note
  (`voices::Pool`) reads the same values as before, because a step at or before the note's frame is in force at
  that tick either way.
- **Its cost.**
  - **Memory.** Only a parameter that takes steps has room for them: 32 more runs, 640 bytes. Smoothed and PerNote
    parameters, and every note's lane, are as they were.
  - **Time.** Which parameters can step is decided once, at `prepare()`, so a smoothed parameter pays one flag test
    per tick.
  - **Measured.** `keel_params_bench` was built twice in one tree, before and after, and the two binaries ran at
    once on two performance cores, swapped each round, four rounds. Every active row was within noise: smoothing
    +0.24 %, host points +0.48 %, all modulated -0.53 %, against an A/A run of one binary against its own copy
    that read up to 0.95 % apart. The inactive row, where none of this code runs, read -15 % and +16 % in two runs.
    That row measures where the linker put the code.
  - **What the first version cost.** It tested every active parameter's smoothing inside the call, and gave every
    parameter room for steps. It cost +2.7 % to +6.0 % on the active rows: 4.1 µs a block with 256 modulated
    parameters, about 1 ns a parameter a tick.
- **Evidence.** In `keel_params_catch_tests`:
  - **Rewritten.** The timing case now lands `kMix` and the stepped `kShape` at their own frames under one block,
    7-frame blocks and 1-frame blocks, and a Linear parameter still holds through its tick. The host-modulation
    case's unsmoothed point lands at 40, not 64.
  - **New.** A step carries the tick's modulation. The 32-step limit holds, and the rest land at the tick with no
    precondition tripped. Repeats and a second point on one frame spend no step. A PerNote parameter stays on the
    tick. A flush steps such a parameter where it happens, whether it was active or not and with the tick's
    modulation.
  - **Elsewhere.** An Instance test and a renderer test that pinned the grid now pin the step. The flush test that
    held a point after the last tick now uses a smoothed parameter, and a new one shows an unsmoothed point after
    the last tick published with its own block.
  - **Unchanged.** The block-plan case already threw off-grid points at the three unsmoothed probes under six
    plans, and is still bit-identical.
  - **Faults.** Thirteen were planted, and each fails a test:
    - every point on the grid again;
    - a step one frame late;
    - a step without the tick's modulation, inside a block and at a flush;
    - no limit (the run storage's precondition fires);
    - a PerNote parameter stepping;
    - the next block continuing the old value;
    - points after the last tick waiting;
    - a second point on one frame appended;
    - a repeat taking a run;
    - a flush that does not step;
    - the next block holding the last block's value after a flush stepped it;
    - a flush that moves the final it publishes.

    Two were missed at first, the appended point and the repeat, and their test was written then.

## Amendment (2026-11-13): a point held for the next tick reaches the store in its own block

Chaos Engine's finding again, in a block-plan test of its own (its scene 5027, and a directed case: one plan
ended the parameter at the host's 0.25, the other at the person's 0.75).

- **The fault.** A point after its block's last tick waits for the next block's first tick (the amendment of
  2026-09-30). The store, the one authoritative value, took it then too: at the start of the next render, and
  before that render looked at the store for what Control had written. So an edit or a load made between the
  two blocks - newer than the point - was written over by it, unless a block boundary happened to lie between
  the point and the edit: then the point had already landed, and the edit won. The block plan chose which
  value the parameter kept (RS-12b), and the store, the host and the editor kept the older one with it.
- **The rule.** The store takes a held point at the end of the block the host sent it in
  (`Pipeline::finishParamBlock`); only the lane waits for the tick (`applyPending` sets the target and no
  longer writes the store). The next render looks at the store after that, so what Control wrote since lands
  over the held point, under every plan. A gesture is asked about in the point's own block as well, as it is
  for a point that lands on a tick: a point that came while a hand was on the control is refused even when the
  hand lets go before the next block. It used to be asked about at the next render.
- **What follows.** `ValueStore::get` has a held point's value one block sooner than the lane and the
  listeners, who hear of it when the lane has taken it (`poll` reads the snapshot's targets). A reset between
  the two blocks keeps the point, which it dropped before: the store has it.
- **Unchanged.** Every lane where nothing is written between a point and the next block, bit for bit: the
  suite's other 90 cases pass as they stood. Per-note points and modulation points are not in the store and
  wait as before.
- **The test.** `Pipeline keeps the newer of a host point held for the next tick and what Control wrote after
  it, under every block plan`: a point at frame 40, Control's word at 50, ticks every 32; five plans, with no
  boundary, one and two between the two; a linear ramp, an exponential, a slew and an unsmoothed parameter;
  an edit, a load, nothing, and a gesture let go at the edit. One lane and one stored value under every plan.
- **Faults.** Seven planted, seven caught: the store written at the next render as before (62 checks fail);
  written in the block and again at the next render; never written; no question about a gesture; the value
  not made legal; the lane never taking the point; the point written and forgotten.

## Consequences

- Sample-accurate automation is uniform across formats and products.
- Slightly higher per-block cost for parameters with active automation or modulation; inactive parameters cost one atomic load.
- The UI can show the value, its host trajectory and the modulated value distinctly, and hosts, presets and the UI never disagree about the value.

## Revisit when

Audio-rate modulation of many destinations makes per-sample lanes the common case (then lane storage strategy is re-benchmarked).
