# Undo and redo

`processor::History` (M40) takes back what a person did in a product's editor. It belongs to the
instance's Control side, beside the `ControlBridge` that every edit already goes through, because
undo is exactly "reverse an edit to the state" and that is the seam where edits happen.

## 1. What a step is

A product's state changes in two shapes, so a step is one of two things.

**A parameter the person moved.** The history hears it from the value store and records the value
before and after by itself: no call site changes, and a knob that is dragged across the screen
becomes the one step it looked like rather than the hundred values it sent. The step is named after
the parameter, so the editor can say "Undo Cutoff".

**Anything broader**, which is bracketed by whoever does it:

```
processor::History::Edit step = history.edit("Load preset");
... whatever the product does ...
step.commit();
```

The bracket takes the state when it is made and again on commit, and keeps both. A bracket that is
dropped without committing records nothing, so a cancelled dialog costs nothing; a bracket whose
change left the state as it found it records nothing either. Parameter changes inside a bracket are
left to it, so a preset that moves a hundred parameters is one step and not a hundred.

A bracket must be opened **before** the change it means to capture, not before whatever publishes
it. The modulation surface is the case that makes this easy to get wrong: `MatrixSurface::setDepth`
and its neighbours write the live matrix at once and `commit()` only compiles and publishes the
plan, so a bracket opened at commit time would snapshot a state that had already changed and record
nothing at all. `MatrixPanel::beginStep` opens it at the top of each edit instead.

The state a bracket keeps is saved in `StateContext::Undo`. Every parameter is in it, as in a
project, the session-only ones and the bypass included, because a bracket may change any of them;
the window's size is not, because undo restores an edit and the window stays the size it is. A
product writes into an undo snapshot what the person can undo, which for most products is everything
it writes for a project, and leaves out what they cannot and what is expensive to copy - a recorded
take, a learned memory - because every preset stepped through keeps two copies of the snapshot. A
load in that context keeps whatever the tree leaves out, and rebuilds whatever it derives from what
the tree restores, as any load does. Until 2026-09-23 snapshots were projects: A Moment In Time,
about to hold a 10-second take, worked out that stepping through its 100 presets would keep about
770 MB, and that undoing a preset load would put back an older take over one recorded since.

The snapshot also carries the engine version the state plays on (ADR-0054), so undoing a preset load
that changed the version puts the old one back with the old sound. Moving a sound to another engine
version is a step of its own: a product brackets `Instance::changeEngine` as it does a preset load, and
the step moves no parameter (`processor_moving_a_sound_to_another_engine_version_keeps_the_sound_and_is_one_step_to_undo`).

## 2. What is not a step

**What the host did.** Values that arrive as automation are tagged `EditSource::Host` and are not
recorded: the host owns its own automation and its own undo, and a plugin that quietly reversed a
host's automation would be wrong. Values a preset load applies are tagged `EditSource::Preset` and
are not recorded either, because the load itself is the step.

**Changes to files.** The preset browser's Load and Import are steps, and so is stepping through
presets with the bar's arrows, because they change the sound. Save, rename, retag and delete change
files on disk, and no state snapshot could take those back; recording them would be a lie about what
undo does.

**A widget's own text.** The multi-line editor of M37 keeps a local history for the text it is
editing, and consumes Ctrl+Z while it has the focus. That is deliberate: a person typing in a field
expects Ctrl+Z to take back their typing, not the knob they turned a minute ago. The editor's
history sees only the keys no element wanted.

## 3. Undoing

Undo sets values back through the `ControlBridge`, so they queue edit events and the host hears them
exactly as it hears a knob. A state step goes through `Instance::loadStep`, which the instance does
not lock for itself, so the history takes the control mutex around it: an undo from the editor is an
entry point of its own, like the host's. Every load asks the host for a parameter rescan, so a rapid
run of undo and redo issues one rescan per step.

A state step takes back what it changed and nothing else. `loadStep` loads the snapshot to go to in
`StateContext::Undo`, but a parameter the step's other snapshot holds at the same value is left
where it is now, inside the same batch, so the audio thread never sees it move: the step did not
change it, and whatever changed it since was not the person's edit. A host that bypassed the plug-in
after a preset load, or automated a value the load did not touch, keeps what it set when the load is
undone; a step that did change the bypass puts it back like anything else. Until 2026-09-23 the whole
snapshot went back, which un-bypassed the plug-in - the fault a preset load had had that morning,
reached another way, and found by review. The model's own tree is still restored whole: which of its
parts a step changed is the product's to know.

`clear()` forgets both directions. A host loading a session is the reason it exists: the state it
sets is a new starting point, and the steps that led to the old one no longer describe anything. Both
adapters call it when a host sets state, so a session load cannot leave a stack whose steps describe
a different session's sound.

A parameter step is applied between `beginGesture` and `endGesture`, because a host is told a value
inside an edit and not outside one: VST3 says so in as many words, and an unbracketed `performEdit`
is a protocol violation. A state step goes out as a preset load does, which queues no per-parameter
events at all; the host learns of it through the parameter rescan every load asks for.

The default is 128 steps. A parameter step costs a few dozen bytes; a state step costs two copies of
what the product writes for `StateContext::Undo`, which is why the two shapes exist at all.

## 4. In an editor

`ui::Editor` owns a history and answers Ctrl+Z, Ctrl+Y and Ctrl+Shift+Z through the scene's
shortcut handler, which sees the keys no element consumed. `ui::HistoryBar` is two buttons over it,
disabled when there is nothing to take back, each saying in its tooltip what it would do.

Several parts of an editor need to hear that a step happened, so the history keeps a list of
observers rather than one handler: each keeps the token it is given and hands it back when it goes.
`HistoryBar` watches for its own buttons; the poly synth's editor watches for its matrix panel, whose
rows are the model's and change under an undo. Neither takes the other's place.

Nothing is reported while a gesture is still moving. A drag extends the step it already made, and
the step's name and both directions are what they were, so a knob crossing the screen costs no
observer work at all.

The history lasts as long as the editor. A plugin whose editor is opened and closed while the
instance plays on loses it; an adapter that wants it to outlive the window would own one and hand it
over, which is not built.

## 5. Limits of this version

- The editor's history, not the host's. CLAP has a draft undo extension in the vendored headers
  (`clap/ext/draft/undo.h`) that is not reachable from the adapter's include graph and which nothing
  implements; VST3 has no undo concept at all, only its edit protocol. A product's undo is its own.
- A state step keeps whole trees, not a difference between them, and compares them only for its
  parameters. Nothing measures what the trees cost yet; a product keeps its large data out of them
  with `StateContext::Undo`. A value the host automated that the step also changed goes back to the
  step's value: that is the step being undone, and the host's next point moves it again.
- A refusal from `Model::load`, an undo step's included, cancels the parameter batch, so the
  parameters and what the audio hears stay as they were (ADR-0027, amended 2026-09-24). Whatever the
  model itself changed before it refused is still the product's to undo: the trees a history holds
  came from the same instance, so a model that refuses its own snapshot is a product defect.
- The framework captures no gesture state, no bus configuration and no lifecycle in a snapshot, so
  an undo does not restore those.
- A state tree holding a NaN never compares equal to itself, so a product whose state can hold one
  records a step for every bracket, even those that changed nothing.
- Two parameters moving at once are two steps: a gesture boundary on either closes whichever step
  was open, so a control surface driving several at once does not collapse them.

## 6. Tests

`keel/processor/tests/history_test.cpp` covers the shape: a gesture collapsing into one step, the
host and preset sources being left alone, a bracket recording one step and an abandoned one
recording none, the limit and the future being thrown away, the host being told what was undone, and
a take recorded after a preset load surviving the load's undo and redo, with no copy of it in the
stack and the window left at its size, and a bypass and automation the host set after a step
surviving its undo and redo while a step that changed the bypass still takes it back.
`instance_test.cpp` holds the undo context itself to saving and loading every parameter, the bypass
included, and to neither saving nor loading the window's size; `pipeline_test.cpp` holds
`ValueStore::loadChanged` to applying only what the other tree holds differently.
`keel/ui/bind/tests/history_bar_test.cpp` covers the editor: the bar following the history, a knob
dragged with the pointer becoming one step, the keyboard reaching the history wherever the focus is,
and the text area keeping its own Ctrl+Z. `examples/poly_synth/tests/poly_synth_editor_test.cpp`
covers the case the surface's shape makes easy to get wrong: a modulation edit really going back,
in a product that has both a matrix and an instance.
