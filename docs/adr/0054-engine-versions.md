# ADR-0054 — Engine versions: a product's DSP version stored with its state, so saved work keeps its sound

Status: accepted (2026-10-03) and built the same day. The policy is the owner's choice of 2026-10-03: option B
of the DSP roadmap, `DSP Researcher and Audio Library\Roadmap\2026-10-03 DSP roadmap.md`, "One decision for
you". The design is the framework's. What a preset does is read here from that choice and recorded as an
assumption (below); the owner may overturn it, which changes one branch.
Amends: the state envelope (`processor::Instance::save` / `load`), `processor::Spec`, `processor::Configure` and
the `processor::Model` concept.

## Context

- **The owner's decision.** Option B, as the owner chose it, reads:
  - "Each instance's state stores a DSP version. New instances and new presets get the current engine, and saved
    sessions reopen on the version they were made with."
  - "References are re-baselined per version, and the old path stays bit-identical under its existing tests. It
    costs a second code path per changed unit, retired only on your word."

  Until Keel stores a version, products build sound changes as options.
- **Who has asked.**
  - The DSP roadmap session asked on 2026-10-03; its first adopters are months out.
  - High Wired Nerves asked the same day, with a fix ready and held for this. Its pulse width is now read per frame
    rather than per span, which is a determinism fix: 131 of its 1,260 generated patches change audibly, a
    difference of −41 dB median and −11.5 dB at worst against the signal. A saved session must keep its old sound.
- **What Keel has.**
  - A state envelope the Instance writes around the product's own tree: the format and its version, the save's
    context, the parameters, and the editor's size. Presets (`presets::encode`) and banks carry the whole envelope.
  - Schema versions with migrations, which change how state is read, never how it sounds.
  - Nothing that says which DSP a saved state was made with.
- **A name already taken.** High Wired Nerves' patch document has an `"engine"` section of its own inside the
  product's tree. The framework writes nothing into a product's tree, so it cannot collide.

**Amended 2026-11-12: the framework's own share.** Until now every changed unit was a product's. The
parameter pipeline is the framework's, and its linear ramps had a fault whose fix changes sound at the bit
level (the summed law drifts and can pass its target; docs/reviews/2026-11-12-review-follow-up.md, section 3).
The rule of this ADR applies to it as to a product's unit: a second path beside the first, the first
bit-identical. `Spec::engine.exactRampsFrom` names the first version that ramps by the exact law (0: none),
and the Instance hands the pipeline the law of the version the state plays on, at configuration and with every
load, as a model hands its own audio path its version.

## Decision

**The version belongs to the state, not to the instance's lifetime.** Whatever was saved plays on the version it
was saved with; only a sound made from nothing gets the current engine.

- **Declaration.** `Spec::engine{current, oldest}`, both 1 by default.
  - A product without the field is engine 1 and nothing changes for it.
  - A product that adopts engine versions declares its existing DSP as 1 and its fixed DSP as 2.
  - `oldest` is the oldest version the build can still play; it moves only on the owner's word.
  - A spec with `oldest` of 0, or above `current`, is invalid.
- **Storage.** The Instance writes `"engineVersion": N` into the envelope, beside `"formatVersion"`, in every
  context, for the version the state it holds plays on, and only when N is above 1. A state that names none plays
  on 1, so a product that never declares a second version saves the bytes it always did.
- **Loading.**
  - **Every load restores its state's version**: a project, a duplicate, an undo step, a preset, and each preset
    of a bank.
  - **A state that has no version** was made before its product adopted engine versions, so it plays on 1.
  - **A version newer than `current`** is refused (`VersionTooNew`), as a newer framework format is. The instance
    keeps the state it had.
  - **A version older than `oldest`** is refused (`Unsupported`). Retiring a version is the owner's word, and the
    framework never plays a retired version as another one.
  - **A version that is not a whole number from 1** is refused as damaged (`Corrupt`).
  - **A fresh instance** plays `current` until something is loaded.
- **What gets the current engine.** A fresh instance, and whatever the product makes from nothing (High Wired
  Nerves: GENERATE, a new empty patch, and KEEP of a sound made that way). A preset saved from an instance that
  reopened an old session carries that session's version, because it is what the person heard when they kept it.
- **Moving a sound to the current engine is a person's act.** `Instance::changeEngine(version)`, on Control, plays
  the instance's own state on another version. It reloads that state on the version given, in the Undo context, so
  everything the state leaves out is kept. The product brackets it in a `History::edit`, as it does a preset load,
  so it is one step to undo: the state History keeps carries the version. The product decides where to offer it
  and how to say what changes. A factory preset moves when its product re-releases it on the new version, as
  content voiced and listened to, never as a side effect of loading.
- **The model is told with the state, so the switch needs no restart.**
  - `Configure::engine` is the version to run, set by the Instance whatever the caller passed, as `link` is.
  - A model that adopts engine versions takes its state with
    `base::Status load(const state::Tree&, StateContext, std::uint32_t engine)`. The Model concept accepts that
    form in place of the two-argument one; the Instance calls whichever the model has. A product that plays more
    than one version without it fails a contract check when its Instance is made.
  - The model hands the version to its audio path with the state it loads, at the same block boundary. There is
    never a block in which the new state plays on the old version, or the old state on the new one.
  - It sizes for every version from `oldest` to `current` in configure(), so a switch allocates nothing.
  - A version whose latency differs reports it through `Configure::link`, as any latency change does.
  - A refused load leaves both the state and the version as they were.
- **Showing it.** `Instance::engine()` answers the version the held state plays on, for an editor to show.
- **What a product does.**
  - It keeps the old path whole while `oldest` allows it.
  - It tests both paths against their references, the old one bit-identical to before.
  - It names the version in its state document.

## Presets: the assumption, and the alternative

The option the owner chose says "new presets get the current engine" and does not say what an old preset does. It
is read here as above: a preset carries its version, as a project does (b). The alternative is (a): loading a
preset moves the instance to the current engine.

- **Why (b).**
  - A person's preset is saved work, and silently changing saved work on a new build is what B was chosen against;
    C was the option that changes it.
  - High Wired Nerves asked for (b), for the same reason. In that product a preset is a sound someone kept, the
    whole patch document, and its promise is that it plays as it did when they kept it.
  - Under (a), a preset saved from an old session would sound different from that session the moment it loaded.
- **What (b) costs.** Old presets and the factory presets never benefit by themselves: the improvements reach them
  through `changeEngine` or a content release.
- **The difference in code is one branch** in `Instance::loadState`, which (a) would add for the Preset context.

## Amendment (2026-11-27): an older project keeps its engine's programs and its engine's defaults

Asked by the Chaos Engine session on 2026-11-13. Two ways an older project still moved to the newest sound:
- **A program change.** A program is a factory preset, and a preset plays on the version it was saved with, so a
  host recalling a program by number moved an older project to the newest engine. A model may keep its programs
  per version (`presets::EnginePresetProvidingModel`: `static factoryPresetsOnEngine(std::uint32_t)`); the VST3
  adapter recalls the program of the version the state plays on. `factoryPresets()` still names what the host
  lists; an index an older table lacks falls back to the newest program.
- **A default that changed.** A state that lacks a parameter took the table's default, which is the newest
  version's. `Spec::engine.defaults` names the parameters whose default a version changed, with the older value;
  a state on a version before `from` that lacks the parameter takes it.
Both are opt-in, and nothing changes for a product that declares neither.

## Consequences

- One mechanism for every product, read from one place.
- State saved before a product adopts engine versions keeps its sound with nothing migrated.
- The second code path is the product's, and so is its cost: two paths to test until the old one retires.
- A model that adopts engine versions must be able to switch between them at a block boundary.
- A product that renders projects offline renders them on their stored version, so offline renders stay
  reproducible (P5).
- **Not covered: a product's own content that is not state.** A wavetable or an impulse file chooses its own
  versioning.
- **Not covered: a build older than the version.** A build made before its product adopted engine versions does
  not know the key, so it would play a newer state on the only engine it has. A product that must stop that
  raises its state schema's version with its first engine version, and older builds then refuse the state as
  newer.

## Built (2026-10-03)

- **What.** `Spec::engine` (`EngineVersions`), `Configure::engine`, `EngineVersionedModel` and the Model concept's
  three-argument load, `Instance::engine` and `Instance::changeEngine`, and `"engineVersion"` in the envelope.
- **Tests.** `keel/processor/tests/engine_version_test.cpp`, ten cases on `testing::VersionedModel`, whose version
  N plays the gain divided by N, so the block after a load shows which version plays; and
  `presets_a_preset_plays_on_the_engine_version_it_was_kept_on`.
- **Faults.** Thirteen were put in one at a time on MSVC Guarded, and each failed at least one of those tests:
  - a save that names no version;
  - a load that ignores the version its state names;
  - a preset moved to the current engine, which is alternative (a);
  - a version newer than `current` played;
  - a retired version played;
  - a version that is not an integer read as 1;
  - the version changed by a load the model refused;
  - an older save's version left in a reused tree;
  - the model told the old version with the new state;
  - a configure that does not pass the version;
  - `changeEngine` reloading the version already played;
  - a spec with any versions accepted;
  - the configuration left on the version from before a load.

## A framework change that alters every product's output (2026-10-07)

This record is about a product's own DSP. A Moment In Time measured the other case, and asked that it be
written down (its D-071). It compared 0.4.0's gate build (a89eeada) with the same product on `main`, which
carries the parameter-path fix of 2026-09-30 (a1e11096): smoothed parameters no longer jump by 0.142 at each
automation point, and a ramp ends one control tick later.
- 108 of Moment's 109 reference renders are bit-identical: all 100 presets, both lenses, the keys' three modes.
- The one that differs automates smoothed controls. One control at a time, under three block plans, 8 of its 9
  smoothed controls change the output. For Level, only the 10 ms ramp after each move differs, 14 to 24 dB below
  the signal. For the grain controls, the grains after the first automated move are a different draw of the
  same texture, at the same loudness.

**Assumed, for the owner to overturn:** a framework change of that kind applies to every engine version a product
plays, and is not versioned.
- A product's engine versions choose its own DSP, not Keel's: no product can keep the framework's old pipeline.
- The change removed a defect - a click at each automation point - rather than changing a sound someone chose.
- It changes only what automation does after a move. State that is not automated plays as before.
- A product that adopts it says so in its state document with what it measured, as Moment did.

A framework change that altered what a product renders with nothing automated, or that was not a fix, would be
another matter: it would need a framework-level version that each product selects from its own engine version,
and the owner's word.

## Open

- **The owner's word on presets**, if (b) is not what they meant.
- **The owner's word on framework changes** (above), if it is not what they meant.
- **High Wired Nerves' generator.** Whether it should prefer candidates that differ between engines is the
  product's question.
