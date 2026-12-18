# ADR-0051 — Static realtime verification of the model layer: the framework annotates its model-facing API first, models opt in, dispatch becomes strict at 0.2

Status: proposed (2026-09-16). No code before the owner decides, and no requirement reaches a product's code before
its session has been asked.
Amends: docs/REALTIME_SAFETY.md RS-7 and L2, ADR-0003.

## Context

**What RS-7 says.** Every out-of-line function that may run on a realtime thread carries `KEEL_RT`
(`[[clang::nonblocking]]`) on its declaration and definition. On clang-cl, `-Wfunction-effects` is an error (L2), so
Clang checks such a body: everything it calls must be annotated, or inline or a template whose body Clang can infer.
RS-7 also said that every indirect call on a realtime path goes through an annotated type, naming
`processor::Instance`'s erasure thunks, `graph::Node`'s virtual functions and the executor's task entries. None of
the three is annotated: `rt::TaskFunction::run` is a plain `noexcept` function pointer. The SIMD dispatch tables
are annotated. MSVC compiles `KEEL_RT` to nothing, so on MSVC the Guarded build's runtime guard (L4) is the check.

**What is annotated** (occurrences of `KEEL_RT` in each module's `include/` and `src/`, 2026-09-16):

| Annotated | Not annotated at all |
|---|---|
| `dsp` 156, `audio` 75, `base` 66, `rt` 65, `sampler` 20, `grains` 16, `graph` 15, `mod` 11 (its kernels), `voices` 10, `simd` 4, `audiofile` 4, `render` 1 | `processor`, `params`, `events`, `spectral`, `conv`, `formats/clap`, `formats/vst3`, `formats/standalone`, `devices/core`, `app` |

The path from a host to a model is not annotated anywhere:
- **Plug-in hosts:** the adapters' process callbacks, then `processor::Instance::process`, `params::Pipeline::render`,
  the erased model holder's virtual functions (`reset`, `process`, `flush`, `modulate`, `prepareBlock`), and the
  model.
- **Graphs:** `graph::Runtime::process`, `Plan::execute`, `Node::process` and `Node::reset` (virtual),
  `StateBlock::reset`, `LaneSource::lane`.
- **Models:** no framework model annotates its entry points: the four example products, the renderer's echo and noise
  models, `graph::PlanModel`. Neither do the `keel new` templates or EARTHQUAKE's and COLLISION's models. High Wired
  Nerves' engine code carries 44 annotations, but it is not a `processor::Model` yet.

**The probe** (2026-09-16, clang-cl 22.1.8, Guarded; uncommitted and reverted). It annotated the ten realtime entry
points of the four example models (20 declarations and definitions), as RS-7 asks. Building them gave at least 37
errors: reference chain 7, spectral freeze 7, granular sketch 4, poly synth 19, where the compiler stopped at its
20-error limit. Nearly every error is a call into the framework's own model-facing API, which has no annotation:

| Called from a model | Errors |
|---|---|
| `processor::Block::lane` | 12 |
| `processor::Block::forEachSegment<…>` (a template; its body reaches an unannotated function, so inference fails) | 2 |
| `mod::Runtime::controller`, `setTempo`, `tick`, `beginBlock`, `endBlock`, `voiceEnvelopeActive` | 9 |
| `voices::Pool::handle`, `tick`, `reportLevel`, `releaseAll`, `finished` | 6 |
| `spectral::Stft::reset`, `spectral::PhaseVocoder::reset`; `grains::GrainEngine::reset`, `grains::LiveRing::clear` | 4 |
| `rt::Executor::run`; `rt::Mailbox<processor::MeterSample>::publish` (a template whose inference fails) | 2 |
| the poly synth's own helpers `applyControls`, `recordTick` | 2 |

**What follows.**
- Clang verifies the leaves: DSP units, kernels, `rt` primitives. It verifies neither the model layer nor the
  framework code between the host and the leaves.
- The guard and the RS-9 conformance templates check those paths only as far as a test drives them. A branch no test
  reaches, such as a voice steal at the pool's limit or a preset change at a block boundary, is not checked at all.
- A product cannot comply with RS-7 today even if it tries, because the framework API it must call cannot be
  verified.
- An unannotated function is not necessarily unsafe. Each one is either a missing annotation or a realtime defect,
  and only annotating it tells which.

## Options

- **A. Strict end to end, now.** Annotate the dispatch chain, and make the model holder's and the node's virtual
  functions `KEEL_RT`. Every model's and node kind's entry points must then verify on clang-cl. It is the strongest
  guarantee. It also breaks the clang-cl build of every product the day it lands: EARTHQUAKE, COLLISION, UnReal
  Reverb, High Wired Nerves and every scaffold. And before any model could pass, the framework's own API would have
  to be annotated, which the probe shows is not a small change.
- **B (recommended). The framework first, models opt in, strict at 0.2.**
  1. **Annotate the framework's model-facing realtime API module by module.** Each module is a reviewed slice on four
     legs, in this order:
     - `processor`: `Block` and the `Instance` process, flush, reset and bypass path;
     - `params`: the `Pipeline` render and tick path;
     - `events`;
     - `mod::Runtime`;
     - `voices::Pool`;
     - `spectral` and `grains`;
     - `rt`: `Executor::run`, the `TaskFunction::run` pointer type and `Mailbox::publish`;
     - `graph`: the `Node` virtuals, the built-in kinds, `Plan::execute`, `Runtime::process`;
     - the adapters' process callbacks and `devices`' stream path.

     Each slice fixes what the analysis finds, and the commit message says whether each finding was a missing
     annotation or a defect.
  2. **A named exemption for erased dispatch.** Until step 4, the two calls through erased types (the model holder's
     virtuals and `graph::Node`'s) sit in `KEEL_RT_DISPATCH_BEGIN/END`. RS-7 lists it as the second sanctioned
     exemption, beside bounded OS calls. It is greppable, and every use names the check that covers the callee: the
     callee's own annotation, or the conformance template.
  3. **Annotate the framework's models and the `keel new` templates.** A new product is verified from its first
     build. Existing products annotate at their own pace, now that the framework's API allows it. The framework
     session asks each product session before touching this in its plans.
  4. **At 0.2, remove the exemption.** The holder's and the node's virtuals become `KEEL_RT`, and a model's or node
     kind's entry points must verify. docs/SDK.md §5 already says a minor version may break source compatibility, and
     the products will have migrated by then.
- **C. Scope RS-7 to what is verified.** The leaves are verified statically. The model layer and dispatch are verified
  dynamically, through the guard and the conformance templates. RS-7 and L2 are amended to say so. It is cheapest and
  honest, and weakest: an allocation on a branch no test reaches ships.

## Proposed decision

B.
- **Not A:** the framework cannot demand of models what its own API does not allow, and a change that breaks every
  product's build at once would stall five sessions.
- **Not C:** the model layer is where products write most of their realtime code. The probe's list already includes
  realtime primitives, `rt::Executor::run` and `rt::Mailbox::publish`, that Clang cannot verify today.

RS-7 is corrected now, independent of this decision. Its claim about the erasure thunks and node virtuals is untrue,
and its "never an allocating overload without the token" must allow the deprecated forms kept for one release.

## Consequences

- **Several framework slices, each with evidence.** The probe's list is the first worklist. Annotating a function
  surfaces its own callees, so the total is unknown until the slices run.
- **No product build breaks before 0.2.** A product gets verification as soon as it annotates its entry points.
- **Templates and inline functions stay unannotated,** as RS-7 says. The probe shows inference failing for
  `Block::forEachSegment` and `rt::Mailbox::publish` only because their bodies reach unannotated out-of-line
  functions. Annotating those callees restores inference.
- **MSVC is unaffected.** The Guarded guard stays the check there.
- **RS-9's templates keep their dynamic role.** A static check proves that no call path can block. A template proves
  determinism and behaviour under block plans. Neither replaces the other.

## What the owner decides

- B, A or C.
- Under B, whether 0.2 is the version at which dispatch becomes strict.
- Under B, the order of the slices, if a product's schedule should move one forward. High Wired Nerves and EARTHQUAKE
  use `voices` and `mod`.

## Revisit when

- Clang's function-effect analysis changes how it treats virtual calls or template inference.
- MSVC gains an equivalent analysis.
- A product needs a realtime entry point that the exemption cannot express.

## Evidence (2026-09-24, clang-cl 22.1.8)

This section is evidence, not adoption. The status and the proposed decision above are unchanged, and nothing here
bears on the choice between A, B and C: it makes B's `rt` slice and the shape of its dispatch exemption concrete.
Everything was measured with clang-cl 22.1.8 only. Keel's floor and CI's Clang legs are Clang 20, which has not run
any of it: NOT VERIFIED on Clang 20. The probes are committed in docs/reviews/2026-09-24-function-effects/:
`probe.cpp`, whose header gives the command and whose comments say what each line reported, and `duplicates.cpp`.
Three of the behaviours are also rows of `keel_function_effects_canary` (docs/TESTING.md), which fails on every
clang-cl 22 build with warnings as errors if they change: an override inheriting `KEEL_RT`, a conversion that adds
the attribute, and template deduction keeping it.

- **(a) An override inherits its base's `KEEL_RT`** with no source change. No product writes an override of the model
  holder: `processor::Instance`'s `ModelHolder` is private, and its only overrides are the framework's own
  `Holder<M>`, instantiated once per model. With `KEEL_RT` on `ModelHolder::process`, the diagnostic appears inside
  `Holder<M>` at its `model.process(block)` call, once for each model whose `process` is defined out of line without
  the annotation, and is reported "in template expansion" (probe.cpp:22, note at :33). An inline or an annotated
  model passes (:26, :27). Annotating `ModelHolder`'s virtuals (A, or B's step 4) therefore makes `Holder<M>` verify
  every model's entry points (`reset` and `process`, and `flush`, `modulate` and `prepareBlock` where a model has
  them) on the day it lands, which confirms what
  Option A says: every product's clang-cl build breaks. No product derives from `graph::Node`; its derivations are
  the built-in kinds, oversample groups and the graph tests, so annotating the Node virtuals reaches the framework
  and its tests only. An override may opt in early against an unannotated base (probe.cpp:41 is clean), which lets
  B's `graph` slice annotate the built-in kinds before the Node virtuals. A call through that unannotated base stays
  diagnosed (:43), which is why B's step 2 needs its exemption until 0.2.
- **(b) An annotated `rt::TaskFunction::run` moves the errors to the construction sites.** Building the aggregate
  from a plain `noexcept` static, `TaskFunction{&Engine::runTask, this}`, is diagnosed as "attribute 'nonblocking'
  should not be added via type conversion" even inside an unannotated function (probe.cpp:55; a plain pointer
  converted the same way, :64), and an annotated static is clean (:56). Every task function then needs `KEEL_RT`.
  There are ten construction sites as of 2026-09-24. Four are in library and example code: `keel/conv`'s
  `convolver.cpp`, `keel/graph`'s `runtime.cpp`, `keel/grains`' `engine.cpp` and `examples/poly_synth`'s
  `poly_synth.cpp`. Six are in tests and benchmarks, which get `-Wfunction-effects` through `keel_add_test` and
  `keel_add_bench`: `formats/clap/tests/clap_adapter_test.cpp`, four in `keel/rt/tests/executor_test.cpp` and
  `keel/rt/bench/executor_bench.cpp`. No product constructs a `TaskFunction`.
- **(c)** Template deduction keeps the attribute, as the Consequences above already say: probe.cpp:75 and :76 are
  clean, and :77 is diagnosed inside the annotated template at :74.
- **(d) A pragma exemption also exempts the destructor of an object declared inside it.** Clang reports a local's
  destructor at the local's declarator, not at scope exit, so the pragma in force at the declaration decides. The
  same local is diagnosed with no region (probe.cpp:86), silent when declared inside a region although it is
  destroyed after it (:91), and diagnosed again when declared after the region (:100), where a call after the pop
  is diagnosed as well (:99). B's `KEEL_RT_DISPATCH_BEGIN/END` should therefore wrap one call expression and declare
  nothing, or take the call as a macro argument.
- **(e)** A fact about the tool, not about Keel: in a translation unit that also defines a `[[clang::nonallocating]]`
  function, clang-cl printed a diagnostic twice at the same position (duplicates.cpp). That definition was the only
  trigger found, and Keel has no `nonallocating`, but no other trigger was looked for; the table above counts by
  callee, and a re-run should count distinct positions.

Since this ADR was written, RS-7 names three sanctioned uses of `KEEL_RT_UNSAFE_BEGIN/END`: bounded OS calls,
terminal failure paths that report and abort, and the kernel wake in `rt::wakeWorkers`. B's dispatch exemption would
therefore be the fourth sanctioned exemption, not the second as step 2 says; the options and the proposed decision
are left as written.
