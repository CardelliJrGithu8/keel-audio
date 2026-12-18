# ADR-0023 — The accessibility model: identity, verbs, notification

Status: accepted (M42, 2026-09-09); the Windows bridge added at M43 and the naming and units work at M44 (2026-09-09)
Supersedes: nothing. Amends: nothing; docs/UI_DESIGN.md §9 is rewritten around it.

## Context

Keel has had a semantic tree since M6c: `Element::describe` fills a `SemanticNode`, `Scene::semantics`
collects them in tree order, and the header has always said that "platform bridges (UIA,
NSAccessibility) mirror the result". Nothing consumed it. When M42 came to build the Windows bridge,
the tree turned out to be a description and nothing more — enough to say what is on screen, and not
enough to build a bridge on:

- **No identity.** A node carried no handle. `Scene::semantics` rebuilds the whole vector on every
  call, so a bridge had nothing to key a provider object on, and no way to say "the thing I was
  told about is this thing". Every platform accessibility API demands a stable per-element id.
- **No way back.** A node carried no route to the element it came from, so a bridge could describe
  the UI and never operate it: no press, no set-value, no select.
- **No notification.** Nothing said the tree, the focus, a value or a state had changed. Platform
  APIs want targeted events ("this property of that element"), not "something happened".
- **Rows and entries were invisible.** A `ListView`'s rows and a `Menu`'s items are data the widget
  paints, not child elements, so a thousand-preset browser was one node whose only detail was the
  selected row's text. The two roles `ListItem` and `MenuItem` had never been produced by anything.
- **Modality was not enforced.** The pointer was contained by a popup; the keyboard was not. Tab
  walked out of a modal sheet into the content behind the scrim (verified, `scene.cpp` collected
  focusables from the scene root). An assistive technology would have wandered there too.

A further constraint decided the shape more than any preference did: `keel/ui/platform` declares
`DEPENDS base ui/paint ui/text ui/core ui/gpu`, and `scripts/check_layering.py` fails the build on an
undeclared include. **A bridge in `ui/platform` cannot see `ui/widgets` at all** — it cannot call
`Button::activate`, `RangeControl::setValueFromUser` or anything else a widget offers. Either the ring
rules bend, or the verb lives in `ui/core` as something an element performs on itself.

## Decision

Keep the ring rules and put the whole model in `ui/core`, where every future bridge can reach it and
no bridge needs to know a widget type. Five parts.

**1. Identity is a slot and a generation.** `SemanticId` is `{uint32 slot, uint32 generation}`, minted
in `Scene::elementAttached` and retired in `elementDetached`. The slot is reused; the generation is
not, so an identity whose element died resolves to nothing for the rest of the session rather than to
whatever later took its place. Generation 0 means "no element", so a default-constructed identity is
naturally invalid. It packs into one 64-bit word for a platform's own handle.

*Rejected:* a pointer with a liveness flag (a screen reader holds references for minutes; a stale
pointer is the crash this design exists to make impossible), and `Element::id()`, the developer-set
string, which is optional, non-unique and absent from most elements in the only editor we have.

**2. Verbs are performed by the element.** `Element::perform(const SemanticRequest&)` takes one of
twelve verbs — Invoke, Toggle, SetValue, Increment, Decrement, SetText, Select, Expand, Collapse,
Dismiss, Reveal, Focus — and a node advertises exactly the ones it will take in `SemanticNode::actions`,
filled by the same `describe()` that fills its role, so the two cannot drift into separate truths. Each
verb maps to one method of one platform pattern, so a bridge translates and never interprets.

The layering rule that forced this turns out to be the thing that makes it safe. Because
`ui/platform` cannot include `controls.hpp`, and `RangeControl::beginGesture`/`endGesture` stay
protected, `RangeControl::perform` is the *only* door to a value edit — and it is `final`, so no
subclass can route around the gesture bracket. A screen reader's edit therefore produces the same
begin/change/end a plug-in host records for a mouse drag. That is asserted directly:
`ui_semantic_value_edit_brackets_exactly_as_a_pointer_drag_does` compares the two callback sequences
and requires them to be identical.

*Rejected:* synthesising pointer and key events (a bridge would have to know where a control is and
what key it answers, and a disabled or scrolled-away control could not be operated at all), and a
public bracketed setter on `RangeControl` (unreachable from `ui/platform`, and it would put the
bracket back where a subclass could miss it).

**3. Notification is pushed, typed, coalesced and delivered at a defined point.** Elements call the
protected `Element::semanticChanged(change, item)` where they already call `requestPaint()`; the
surface queues, coalescing on `(change, id, item)` - and, since 2026-11-13, on the container's item epoch
as well, so an event for a row that has since been replaced is not folded into one for the new row - so a one-second knob drag leaves one
`ValueChanged`; `Scene::frame()` flushes at the end of every frame, so a bridge is never called in the
middle of a mutation. A queue that would exceed 256 collapses to a single "re-read everything", which
loses nothing because the tree, the focus and liveness can all still be asked for. With no listener
the whole scheme costs one increment and a branch.

`Meter` deliberately emits nothing: it changes every frame, and a wall of them would fill any queue
forever. A meter is read on demand.

**4. Rows and entries are a second axis, not nodes.** `Element::itemCount`, `describeItem(index, …)`
and `itemAtPoint(local)` let a container describe what it paints without materialising elements. A
1000-row list stays **one** node with `itemCount == 1000`; a bridge fetches only the rows the user
actually visits. A container's `itemEpoch` moves whenever its items are replaced, so a reader parked
on row 413 learns that row 413 is now a different preset — which matters because a preset browser
refills its list on every keystroke of its search field.

*Rejected:* real child elements per row (≈200 KB resident for 1000 rows, plus 1000 entries in every
layout pass and 1000 identities), flattening items into the tree (≈2000 string constructions on every
walk), and a recycled pool of proxy elements (recycling makes identities unstable, which is the one
thing this design forbids).

**5. Modality is a focus scope, computed and never cached.** `Element::setFocusScope(FocusScope::Modal)`
— one line in `Popup`'s constructor, which `Sheet` and every dropdown list inherit, and one in
`PresetBrowser`. `Scene::modalScope()` walks the tree, *pruning* at any invisible or disabled element,
and returns the surviving scope with the highest open serial. `focusNext` collects from the scope, and
`setFocus` refuses a target outside it, so Tab and the programmatic route are shut together. The verb
gate in `SemanticSurface::perform` checks the same scope, so a bridge that ignores the `modal` and
`inert` marks in the tree still cannot press the button behind a sheet. One verb passes the gate since
2026-11-13: Collapse on the element a scope was opened for (`Scene::setModalCollapseOpener`, which
`Popup::openFor` sets), so an assistive technology can close a dropdown's list from the dropdown.

Pruning rather than filtering is deliberate: hiding a popup — or an ancestor of one — simply stops it
confining, instead of trapping the keyboard inside an invisible subtree. A scope *stack* on the scene
would leave a dangling entry in exactly that case, which is the bug class this milestone also fixed in
`ui::Editor` (its `History` was destroyed before the scene whose tree watched it).

A serial rather than tree order decides which scope is innermost, because a `Dropdown` builds its
popup once and thereafter only shows and hides it: tree position records when it was *first* used, not
when it was last opened.

## Consequences

- A bridge's whole vocabulary is `SemanticId`. `SemanticSurface::resolve` is private, so there is no
  public route from an identity to a pointer a bridge could outlive.
- The surface is a `shared_ptr` that deliberately outlives its `Scene`. `~Scene` closes it *before*
  the tree comes apart, so a screen reader still holding one is told "gone" from every call rather
  than dereferencing a corpse. Neither a plug-in host's detach/re-attach cycle nor an outright editor
  teardown depends on ordering luck.
- **Tree shape is unchanged.** The exact node-count assertions in `widgets_test.cpp` and
  `scene_test.cpp` still hold, which is what makes the change reviewable. The duplicate reading a
  control's own label caused is fixed by marking those labels `presentational` rather than by removing
  them.
- Measured on a 4K editor of 144 knobs and 48 meters: 624 nodes, ~49 µs per full rebuild, **zero
  allocations** when the output tree is reused. The wider node and the new clip test cost nothing
  measurable. A bridge is therefore free to poll and diff, though it should navigate by identity.
- Everything is Control-thread only. A real in-process UI Automation provider is called on RPC threads
  and must marshal; that is M43's problem, and `version()` plus `describe(id, …)` is the shape a
  double-buffered snapshot would be built on if marshalling proves too slow under a screen reader.

## The Windows bridge (M43)

The provider is a translation and holds no policy of its own, which is what the model was shaped to
allow. `keel/ui/platform/src/windows/win32_accessibility.cpp`: one `NodeProvider` class serves every
node and every item, implementing `IRawElementProviderSimple`, `Fragment`, `FragmentRoot` and the
seven pattern interfaces the verbs map onto; `WM_GETOBJECT` with `UiaRootObjectId` answers with the
root through `UiaReturnRawElementProvider`; a runtime id is `{UiaAppendRuntimeId, slot, generation}`
and, for an item, the index and (since 2026-11-13) the container's item epoch after it, so the identity the model guarantees is the identity the
platform sees. The whole of `ui/widgets` stays invisible to it, as the layering check requires.

Five things were measured rather than assumed, and three of them contradicted what was expected:

- `WM_GETOBJECT` with `UiaRootObjectId` returns a **non-zero** reply even with no client attached.
  What cannot be done without one is decoding it: `ObjectFromLresult` understands the older
  accessibility objects, not a UI Automation provider, so a client uses
  `IUIAutomation::ElementFromHandle`.
- A UI Automation **client may not run on the provider's own thread**. The first end-to-end test did
  and failed at `FindAll`; the test now runs the client on a thread of its own while the test thread
  pumps messages, which is what a screen reader actually is.
- **UI Automation caches a window's provider tree**, and a client asking again after the window has
  gone is served that cache: it walks a dead tree and reads empty names. `UiaDisconnectProvider` on
  the root before the bridge detaches is what prevents it. The documented
  `RPC_E_CANTCALLOUT_ININPUTSYNCCALL` restriction is about cross-thread sends, which `InSendMessage`
  reports, so the call is guarded by it rather than avoided.
- **A provider outlives the bridge it reads through.** The first version gave every provider a raw
  pointer to the bridge and deleted the bridge on teardown; AddressSanitizer caught the
  heap-use-after-free that the MSVC legs did not, in the very test written for that hazard. What a
  provider needs now lives in a `BridgeState` held by `shared_ptr`: the window owns one reference,
  every provider owns another, and the state dies with the last of them — so a detached provider
  reads a live object that simply says "gone". This is the same principle as `SemanticSurface`
  outliving its `Scene`, one layer out.
- The provider declares `ProviderOptions_UseComThreading` and refuses any call arriving on another
  thread with `RPC_E_WRONG_THREAD`. On the single-threaded apartment the window establishes, COM
  marshals a client's calls onto the UI thread and the guard never fires. A host that runs its UI
  thread in a multi-threaded apartment would get no accessibility rather than a race, which is the
  honest trade: the scene has no lock and is not going to grow one for this.

## What a screen reader actually says (M44)

M43 made the bridge correct. Dumping the semantic tree of the one editor Keel ships showed it was
not yet *useful*: 79 nodes, flat, and the names were internal identifiers. A reader said "editor
pane", "output pane", "matrix-sources list"; the meter had no name at all; the four parameter groups
were loose `Label`s beside their knobs rather than groups containing them; and a filter at three
kilohertz reported "0.5 out of 0 to 1" to the platform while the text beside it read "3000 Hz".

- **A name is not an id.** `Panel`, `Meter`, `ListView`, `ScrollView` and `Tabs` took their accessible
  name from `Element::id()` — a developer's lookup key. They no longer do. `Element::setAccessibleName`
  is the product's own word for a thing, and it wins over what a control says about itself and over
  the tooltip. A `Panel` earns a place in the tree by being named: an unnamed one is a box only the
  layout cares about, which is what it always was, and a named one is the group its heading names.
- **An empty label is not a stop.** A `Label` with no text reports no role, so a status line with
  nothing to say is silent rather than a node a reader steps over. It returns the moment it has text.
- **The range is the one the person is shown.** `RangeControl::setPlainRange` carries the parameter's
  own minimum, maximum and the conversions between those and the normalized position, which
  `ParameterBinder` fills in from the mapping — the only thing that knows the curve. So the platform
  reports 3000 out of 20 to 20000, the step is measured where the control is standing (a parameter's
  curve makes one position worth more hertz at one end than the other), and a value set in those
  units lands through the curve rather than across it. The large change is measured the same way:
  what one Page Up moves from where the control stands (`SemanticNode::largeStep`), which on a
  stepped control is whole positions rather than ten steps. A control nobody told about units reads
  0..1, as it did before. `SemanticRequest::value` was documented against "the node's own advertised range"
  in M42 precisely so this arrived without breaking anything written against it.
- **The bridge offers the text.** A node with a value string offers `IValueProvider` whether or not it
  can be written, with `get_IsReadOnly` saying which, so a reader can announce "3000 Hz" rather than a
  bare number.

The check that keeps it true is a *product* test, not a framework one: the framework can only offer a
way to name things, and whether a product used it is exactly what goes wrong quietly.
`poly_synth_editor_says_something_about_everything_it_shows` walks the shipped editor's tree and
requires that everything a reader can land on has a name, that no name is one of the ids the editor
uses, that no two groups share a name, and that every range reports real units. The editor went from
79 nodes with the names above to 81 with structure and none unnamed.

**LabelledBy is still deferred**, and now for a sharper reason than before: a relation needs a
reference to another element, and a raw `Element*` is the dangling-pointer class this whole design
exists to avoid — the safe form needs an identity, and an identity does not exist until the element
is attached, which is after most products have built their tree. `setAccessibleName` covers every
case the shipped editor actually had.

## Deferred, and why

Text patterns over `TextField`/`TextArea` (a partial one misbehaves worse than none, and there is no
offset-to-rectangle in either widget); an accessible-name override (a `std::string` on every element
for a field a handful would set — it belongs in a sparse table keyed by identity the day a product
needs it); inferring a name from a neighbouring label (most likely of all to announce the *wrong*
name, and a relation is the right primitive, not deletion); real parameter units on range controls
(needs `ui/bind` to push the table's range and unit down — `SemanticRequest::value` is defined against
the node's own advertised range precisely so this arrives later without breaking anything); live
regions and an announcement channel; grid and table patterns for the matrix panel; multi-select and
tri-state; and `ParameterBinder`'s raw element pointers, which this milestone's identity is the right
fix for but which belongs to a change that can retest every binding path.
