# Keel — Presets

Presets are how a product's sound travels: between sessions, between users, from the vendor to
the customer. Keel keeps the format in one place (the `state` module's envelope), the files in
one place per user, and the loading path in one place (the instance), so that a preset written by
hand, saved from the editor, dropped by a host or embedded in the product behaves the same.
Module: `keel/presets` (Ring 2, ADR-0022); UI: `ui::PresetBar` and `ui::PresetBrowser` (`keel/ui/bind`).

## 1. The file

A preset file is the `keel-preset` envelope (`keel/state/preset.hpp`): metadata and one tree per
module, where the "module" is the instance's whole state tree, the same document
`processor::Instance::save()` writes and hosts store (parameters as plain values by id, the
product's module tree with its layout `version`, and whatever the product keeps there, such as
the modulation matrix of the templates and the poly synth).

```json
{
  "format": "keel-preset",
  "formatVersion": 1,
  "meta": {
    "name": "Pad", "author": "Keel", "description": "...",
    "productId": "org.keel.examples.poly-synth", "productVersion": 16777216,
    "frameworkVersion": 65536, "createdUnixTime": 1788004800, "tags": ["Factory", "Pad"]
  },
  "modules": {
    "format": "keel-instance", "formatVersion": 1,
    "parameters": { "synth.cutoff": 2000, "synth.attack": 0.8, "...": 0 },
    "poly-synth": { "version": 1, "matrix": { "...": 0 } }
  }
}
```

Saved presets are pretty JSON (they diff, they travel by mail, they can be edited); the binary
envelope (`KLST`) and a bare instance tree (what `Instance::saveBytes()` writes) load as well.
The extension is `.keelpreset`. A parameter the file does not carry is reset to its default: the
live value is replaced, not kept, so a preset is a whole sound and never an overlay. The bypass and
`params::NotInPresets` parameters are the exception (see below). An unknown parameter is ignored, a
missing module tree loads the product's defaults (the templates rebuild their default matrix), and a
module written by a newer layout version migrates through the product's chain (ADR-0014); a newer
envelope version is refused.

A parameter in physical units (`params::Spec::physicalUnit`, KR-03 of the Electrical Abstractions
work, 2026-12-10) has a device range, and a stored value outside it is **refused, not clamped**:
the parameter takes its default, as a value of the wrong type does, and the load report counts it
in `refused` and names it in `refusedKeys`, so a preset carrying 1 mA for a 500 uA bias current is
never quietly read as 500 uA. Not a number is refused too. Ordinary parameters still clamp and
count `clamped`. The range is compared as the float it is held in.

**A preset is a sound, so some parameters are not in it.** The bypass, and any parameter a product
flags `params::NotInPresets` (a performance switch the player holds, a hold, a capture), are neither
saved into a preset nor changed by loading one - not read when a file carries them, not reset when
it does not - while a project and a duplicate keep them like any other value. The load leaves them
alone inside the store's one batch, so the audio thread never sees them move. Before 2026-09-23 a
preset load reset both: A Moment In Time's EXPAND switched off on every step through its presets,
and a preset loaded on a bypassed plug-in un-bypassed it. The model's own session state is the
model's to keep out of a preset (`StateContext`); the check that would hold a model to it is still
a backlog row. KEEP's "kept already" rests on it too (§4, 2026-10-05).

**A preset plays on the engine version it was kept on** (ADR-0054, 2026-10-03). A product that ships a
sound-changing fix as a new engine version (`Spec::engine`) stores the version in every state it saves,
as `"engineVersion"` beside `"formatVersion"`, and a preset is saved work like a project: loading one
puts the instance on that version, and a preset that names none plays on 1. A bank copies its presets
byte for byte, so each keeps its own version. Only a sound made from nothing gets the current engine. A
person moves a kept sound to it with `Instance::changeEngine`, which a product brackets as one undoable
step, and a factory preset moves when its product re-releases it.

**A preset belongs to a product.** Every product writes the same format, so a file from another
one parses cleanly and then matches nothing: without a check the load would find none of its keys,
reset the patch to its defaults, report success, mark the state clean, and let the next save write
that over the user's file. So `loadBytes` — the single funnel every load goes through, including
`loadFile` and `Library::load` — compares `meta.productId` with the instance's `spec().id` and
refuses a mismatch with `InvalidArgument` before touching the instance. A file that claims no
product is still taken: a bare instance tree carries no metadata, and so does an envelope written
before the id was recorded. The id is the product's, not the version's: a preset from an older or
newer release of the same product loads and migrates as before. `keel params export <model> --format schema`
prints the JSON Schema of the `modules` document for validation and documentation.

**Categories are tags (M22).** `meta.tags` carries the categories and any other keywords. A
preset's *category*, what the browser shows and filters by and what a host sees as a feature,
is the first tag that is not an origin word (`Factory`, `User`). A factory preset whose envelope
carries no such tag takes its table's category (the `keel embed` entry's), and the CLAP provider
reports that category as a feature too. The library reads the envelopes when it lists: a
factory table once, a user file whenever its write time changed.

## 2. The library

`presets::Library` is a product's presets for one instance: the **factory** presets (bytes with
static storage, embedded through `keel embed`, in their table's order) followed by the **user**
presets (files in the user directory, sorted by name). The user directory defaults to
`<data>/<vendor>/<product>/Presets`, where `<data>` is `%APPDATA%` on Windows,
`~/Library/Application Support` on macOS and `$XDG_DATA_HOME` (else `~/.local/share`) on Linux;
the vendor and product come from the spec, made safe for a path. A product may pass its own
directory (tests do).

| Call | Effect |
|---|---|
| `load(i)`, `next()`, `previous()` | loads an entry with `StateContext::Preset`; it becomes `current()`; wrapping navigation |
| `saveAs(name, author, description, tags)` | writes the state as a new user file (a safe, unique file name from the name) with that metadata and makes it current |
| `saveNew(name, author, description, tags)` | the same, never over a file: `saveAs` takes the current preset's own file when the name is its name, and this takes the next free name ("`<name>` 2"); what KEEP writes (2026-10-02) |
| `save()` | overwrites the current user preset, keeping the file's author, description and tags; a factory preset is saved as "`<name>` copy", carrying the factory category as a tag, and with no current preset the sound is saved as a new "Preset" (a unique file name) |
| `remove(i)` | deletes a user preset's file |
| `rename(i, name)` | renames a user preset (M18): the envelope's name and the file, moved to a safe, unique name; a current preset stays current |
| `retag(i, tags)` | rewrites a user preset's tags in place (M34): the envelope's tags, the first its category; the file stays where it is, a current preset stays current, the change is reported |
| `rescan()` | re-lists the user directory, keeping the current entry by identity |
| `detach()` | forgets the current preset when the product replaces the sound with one that is no preset's, as High Wired Nerves' GENERATE and its steps through the session's history do: the bar reads "(no preset)", Save writes a new preset ("Preset") instead of over the last one, and KEEP keeps the new sound. The entries, the files and `modified()` are untouched (2026-10-06, High Wired Nerves' IMPROVEMENT_PLAN item 12). Only the product can tell a new sound from an edit of the preset, so the library never detaches on its own |
| `categories()` | the distinct categories of the entries, sorted without regard to case |
| `modified()` | the control bridge's dirty flag: a person edited since the last load or save. The host's automation never sets it, and neither does a model that changes its own state without telling the bridge; KEEP asks `matchesCurrent()` (§4) |
| `matchesCurrent()` | whether the instance holds the sound the current preset had when this library last loaded or saved it: the state a preset of it would hold (`StateContext::Preset`), compared with what the load left or the save wrote, whoever has changed what since - a person, the host's automation, the model, an engine change. False with no current preset. What KEEP asks (2026-10-05) |
| `setOnChange(fn)` | UI-thread callback after the current entry or the list changed |

The free functions do the work without a library: `decode()` (envelope or bare tree to metadata
and state), `loadBytes()` / `loadFile()` into an instance, `encode()` and `metadataFor()` from an
instance, `userDataDirectory()`, `defaultUserDirectory()`, `safeFileName()`. An `Entry` carries
the name, the category, the author and the tags; `matches(entry, text, category)` is the search
the browser uses (every word of the text somewhere in the name, the category, a tag or the
author, case-insensitively; a category by equality with the entry's category or a tag) and
`categoryOf(tags, fallback)` the category rule, both there for a product's own browser.

## 3. Where presets load

- **`Instance::loadBytes()`** accepts the envelope and unwraps it, so every path that loads state
  bytes loads presets: the CLAP and VST3 state extensions (a host's own preset browser hands the
  plugin the bytes it saved), `keel-render --load-state`, the standalone host's sessions.
- **The standalone app**: `--preset <file>` loads a preset after the session and before `--param`.
- **CLAP preset discovery** (M17, `clap.preset-discovery-factory/2`, `formats/clap/src/preset_discovery.cpp`):
  every bundle exports one provider, `<plugin id>.presets`, which declares the `keelpreset` file
  type and two file locations, the product's factory presets and the user directory, and answers
  `get_metadata` from the presets' envelopes: name, creator, description, creation time, the tags
  as features plus the plugin's own categories, and the plugin id (a file's factory or user flag
  comes from its location). At each indexing the provider installs the embedded factory
  presets as files under `<data>/<vendor>/<product>/Factory` (refreshed when the embedded bytes
  change) and records their names beside the folder in `Factory.installed`. A file the record
  names that this build no longer ships is removed first, since hosts list everything in the folder
  as factory content, and one that cannot be removed (a host holding it open) stays in the record
  for the next indexing; a file the provider did not install, or one installed before the record
  existed (2026-09-23), is left alone. Hosts crawl files one preset at a time, and clap-validator 0.4.1 deadlocks on a plugin
  (container) location with more than one preset (its `begin_preset` locks its result mutex and
  then locks it again in `flush_preset`), so the container is answered but not declared. Windows
  locations are spelled the way hosts index them (`/C:/Users/...`); both forms open. clap-validator
  0.4.1 runs its `preset-discovery-descriptor-consistency` test; its `-crawl` and `-load` tests open
  the leading-slash locations it demands without converting them, which Windows rejects (error
  123), so `scripts/validate_clap.py` excludes those two on Windows and says so (set
  `KEEL_CLAP_VALIDATOR_ALL=1` to run them anyway; they run on macOS and Linux). The adapter's
  fake-host test crawls the container and the installed files in both path forms; a second one,
  in a data folder of its own, removes an earlier build's presets (one with a leading dot, one
  recorded with CRLF), keeps a file the provider did not write and the files record lines try to
  reach outside the folder by a separator, a backslash or a drive path, and keeps in the record a
  name it could not remove.
- **CLAP `clap.preset-load`**: `from_location` loads a preset *file* (`CLAP_PRESET_DISCOVERY_LOCATION_FILE`)
  or an embedded factory preset by the load key the provider gave out (its name), reports
  `loaded` or `on_error` to the host, and marks the project dirty as after any state change.
- **VST3** (M17): the root unit carries a program list, "Factory presets", over the model's
  factory presets, and a program-change parameter ("Preset", the last parameter: a list,
  automatable, `kIsProgramChange`). Selecting a program loads the preset; a change by automation
  is applied on the main thread's pump (loading allocates). Presets also arrive through the
  state contexts (`IStreamAttributes` marks a preset stream).

## 4. The preset bar and the browser

`ui::PresetBar` (`keel/ui/bind/preset_bar.hpp`) is previous / name / next / Browse / Save, then KEEP,
EXPORT BANK and IMPORT BANK (2026-10-02, below), over a library the bar owns for the editor's
instance. The label shows the current preset and a trailing
`*` while a person's edits are unsaved (`modified()`, below); it refreshes on the bar's own actions, on
library changes and on every parameter change it hears from the value store. An editor adds one line:

```cpp
presets_ = &header.emplace<PresetBar>(instance(), presets::Library::Config{factoryPresets(), std::string(), true});
```

Clicking the current preset name opens this same browser, including when it says `(no preset)` or
`No presets`. The name is focusable: Enter and Space open it, and assistive technology can Invoke
it. Opening the bank changes no sound; choosing a preset is a separate action. A cancelled press
or a secondary click does not open it. Closing returns focus to the name when it opened the bank.

The bar owns the library so that lifetimes stay simple: both die with the scene, before the
instance. `factoryPresets()` is the product's table from `keel embed` (below).

**Browse** opens `ui::PresetBrowser` (M18, `keel/ui/bind/preset_browser.hpp`): a panel dropped
below the bar with a search field, a category pane beside a `ListView` of every preset that
passes the filters (a "Factory" section with the categories at the right, then "User"), a
`TextField` for the name and one for the tags (comma separated; the first tag is the category), and the actions:

| Action | Effect |
|---|---|
| double click, Enter, Load | loads the selected preset; the browser stays open for auditioning |
| Save as, Enter in the name field | `saveAs(name, {}, {}, tags)` with the fields' texts ("Preset" when the name is empty; the tags field's entries trimmed, empties and duplicates dropped, none when it is empty); the new file is selected |
| Rename | `rename(selected, name)`: user presets only, the file moves with the name |
| Retag, Enter in the tags field | `retag(selected, tags)` (M34): user presets only; the entry's category is its first tag and the pane follows |
| Delete | asks for a second press (the button reads "Confirm"; a selection change disarms it), then `remove(selected)` |
| Close, Escape, a press outside the panel | closes |

Selecting a row puts its name and tags in the fields (a preset without tags shows its category, a factory
table's, say, so Save as carries it); Rename, Retag and Delete are disabled for factory presets;
the status label at the right reports the last action or its error. Every control carries a
tooltip saying what it does, so a product's help layer covers the browser without setting its own;
until 2026-09-25 Load, Delete, Close, the three fields and the two lists had none. The lists are
named for what they hold ("Presets", "Categories"), which keeps an assistive technology from reading
their tooltips as their names. The browser is a scrim
under the scene root (it paints over the editor and swallows presses beside its panel), created
by the bar on first use and then shown and hidden: an element is never destroyed from inside its
own event. The bar re-anchors it on every layout, focuses its list on opening and gives the
focus back to Browse on closing; when either leaves the scene the two forget each other.
`keel-ui-demo --poly --browser --screenshot x.png` renders it.

**Search and categories (M22).** The field above the lists narrows the rows as it is typed:
every word must occur in a preset's name, category, tags or author (`presets::matches`). The
pane at the left lists "All" with the library's size and each category with its count
(`Library::categories()`); selecting one keeps only its presets, and the two filters combine.
A selection the filters hide is dropped, the category selection survives refreshes by name,
and when nothing passes one header says "No matches".

**Its size (2026-09-27).** The owner, through COLLISION: "I don't like this preset browser layout. It's
too small and I'd like users to be able to adjust the size as they like." At COLLISION's preferred
686 x 297 the panel was a fixed 480-wide strip under the bar, 209 tall. Every row shrank to fit it, so
the name fields and the six buttons were cut through their text and four presets showed. Now:

- **The rows keep their height.** Only the two lists give way when room is short, down to three rows
  (`kMinimumListRows`), which with the fixed rows at their measured height is `minimumPanelSize()`.
  The rows do not shrink in their flex column any more: every row that did had shared the lists'
  overflow, which is how the name row was cut even in a panel with room for it.
- **It opens larger.** The default is 640 wide (`kDefaultWidth`) and ten rows tall
  (`kDefaultListRows`), fitted to the editor. It sits below the bar where it fits there, otherwise
  as far up as it needs, never above the top margin. COLLISION's editor gets 640 x 281, its lists
  129 tall.
- **A grip in the bottom-right corner resizes it.** The pointer shows the diagonal resize cursor. A
  drag moves that corner only, between the minimum and the editor's edges. It never closes the
  browser, even released outside the panel. After a drag the panel stays where it was while the
  browser is open, so letting go never moves it; the first version moved it back under the bar,
  which the picture showed. A double click returns it to the default.
- **The size is remembered.** It is in scene dip, so the editor's zoom scales it. The browser keeps
  it while closed, and writes it to `preset-browser.json` beside the product's user presets
  (`kSizeFile`), so the next editor opens at it. The library ignores any file that is not a preset.
- **A panel is never larger than its editor.** One too short for even the minimum (500 x 180; no
  product's is) fills the editor, with the fixed rows whole and the lists given what is left.
- **Inside a plug-in window it can at most fill the window.** A browser in a window of its own is a
  separate decision.

### Import and export (M38)

Import asks for a preset file and copies it into the library: the bytes are read, decoded (which
is what decides the file is a preset at all, not its extension), loaded into the instance so the
sound comes with it, and saved as a user preset carrying the envelope's name, author,
description and tags. Importing the same file twice leaves one preset, because the library keeps
the current preset's own file free for a save under the same name. A preset file dropped
anywhere on the browser takes the same path, so a pack downloaded into a folder can be dragged
straight in. Export writes the selected user preset's own bytes wherever the user says, so what
leaves is the preset as it was saved rather than a re-encoding of the current state; a factory
preset or no selection answers "Select a user preset", as Retag does. Both buttons are disabled
where the host has no file dialogs (docs/UI_DESIGN.md §10), and dropping is then the only way in.

### The owner's order, KEEP and the banks (2026-10-02)

The owner, with Chaos Engine's bar (`<`, name, `>`, Save, Browse) and High Wired Nerves' row (the same
bar, then KEEP, EXPORT BANK and IMPORT BANK) side by side: Browse belongs to the left of Save, right next
to selecting presets, and the default should look like High Wired Nerves' row and do all that it does,
Browse still to the left and Save to the right. So every product's bar reads `<` name `>` Browse Save,
6 dip apart (`kGap`), then KEEP, EXPORT BANK and IMPORT BANK, each 14 from what is before it
(`kGroupGap`), which is how High Wired Nerves' header spaced them.

- **KEEP** (`keep()`) saves the sound playing as a new user preset tagged Favourites, through
  `Library::saveNew`, so never over a file - not even the current preset's, which `saveAs` takes
  under the same name. It is named after the preset it started from and numbered past every preset's
  name, a factory preset's included: a kept "Pad" is "Pad 2" beside the factory "Pad", and kept again
  it is "Pad 3", not "Pad 2 2". A trailing number is counted on only when the name without it is a
  preset's, so "Studio 54" stays itself. With no preset it is "Kept sound". The preset's category
  comes along as a second tag. While the sound is still the one the current favourite was loaded or
  kept with (`Library::matchesCurrent`), KEEP says the preset is kept already and writes nothing, so a
  double click makes one preset. Once anything a preset holds has moved, by a person, the host's
  automation, the model's own editing or an engine change, it keeps the new sound (below, 2026-10-05).
  A product names and tags what it keeps itself with `setKeeping`; High Wired Nerves names a generated
  patch after its archetype and seed.
- **EXPORT BANK** asks where to write every user preset as one bank, suggesting "`<product>`
  bank.keelbank"; **IMPORT BANK** asks for a bank and adds its presets to the person's. A host without
  file dialogs gets a sentence saying so.
- **Messages.** What KEEP and the bank buttons did, or why they could not, goes to a product's own
  status line through `setOnReport`. Without one the bar opens the browser with the message in its
  status line; a kept sound needs no message, since the label shows it by its name.

**A bank** (`presets::bank`, `keel/presets/bank.hpp`) is High Wired Nerves' `keel-preset-bank` v1, which
it wrote and read from 2026-09-25, promoted with the format unchanged, so a bank made by either reads in
both. It is one pretty JSON document, `{"format": "keel-preset-bank", "version": 1, "productId",
"name", "created", "presets": [{"name", "preset": <the envelope as its file holds it>}]}`, with the
extension `.keelbank`. An export carries each user preset as its file holds it. A preset that cannot be
read as a JSON preset of this product is left out and counted (`Exported::skipped`, with the first
reason); High Wired Nerves' export failed as a whole on it, so one damaged file stood between a person
and a backup of everything else. An import checks the bank's format, version and product, then each
preset through the decoder and its product. It writes each preset under its own name, as "`<name>`
(2)" and on when another file has the name (High Wired Nerves' spelling, so that a bank imported in
both is recognised). It skips a preset whose file is there byte for byte, never writes over a file, and
rescans the library. A preset refused on its own is counted with the first reason (`Imported`), not
an error. Found while promoting it: inside the `bank` namespace a constant named `kFileExtension` hid
the preset files' own, so imported presets were written as `.keelbank` files the library never lists.
The round-trip test caught it, and the bank's extension is now `kExtension`.

**Room.** With Keel's default theme every button takes 719 dip, the bar folded into its menu 432, and
the five preset buttons alone 379, measured by `preset_bar_test.cpp`, which prints them. A bar given
less room than every button folds (`fold()`): KEEP and the bank buttons become the items of one "..."
menu (Keep, Export bank, Import bank), and with less still that goes too, leaving the five.

- **What it asks for** is the room of one fold, whatever fold it is in, so the fold never feeds back
  into the room it is given: `setPreferredFold`, by default `Fold::Menu`. An editor laid out at its
  preferred size then has every action in reach, for at most 53 dip more than the bar asked before
  (`Fold::Hidden`). `Fold::None` asks for every button, for an editor that makes room for the whole
  row; Keel's template does (below).
- **Spare room and short rows.** A row with room to spare gives it to the bar first (`kGrow`, a
  thousand times a spacer's weight), up to the room of every button (its maximum width, unless a
  product sets one). A row short of room takes it from the bar first (`kShrink`), so the bar folds
  before a title beside it is clipped; at an editor's old minimum width the bar is back to its five
  buttons and nothing else moved. Short even of those, its buttons crowd, as they did before, and the
  title still stays whole.
- **New products** (`keel new`, `tools/keel/templates/editor.cpp.in`) put the bar on a row of its own
  under the title and ask for every button, so a plug-in built from the template opens with the whole
  row, as High Wired Nerves' does. COLLISION and Chaos Engine 0.2 had already given theirs a row of
  its own, for the same reason: beside a title and switches, the bar and they take the room from each
  other.

Two earlier versions were wrong, and each was caught before it was committed. The first asked for the
room of every button. That widened the poly synth's and EARTHQUAKE's preferred sizes past the 1180 dip
their tests allow, and the full suite failed them. The second asked for the five preset buttons alone.
Every test passed, but the four standalone apps opened in real windows showed KEEP and the banks out of
reach in three of them, the poly synth, EARTHQUAKE and Spectral Scrambler: each header had less to
spare than the 53 dip the menu needs, which the fold they showed proves. At its preferred size, Spectral Scrambler's fixed-width header
still shows the five preset buttons. That is that product's room to give, not the bar's.

### What KEEP compares, and what the `*` means (2026-10-05)

Codex found the defect in LODESTONE Alpha 0.4 (`CODEX HANDOFF.md` in the main checkout, 2026-10-03). KEEP on a
favourite that only the host's automation had changed answered "kept already" and wrote nothing, while the open
editor showed the automated values. KEEP asked `modified()`, the control bridge's dirty flag, and only a person's
edits set that flag. That is on purpose: the flag also tells the host its project changed (`HostLink::stateDirty`),
and a host must not hear that its own automation changed its project. Since `4e246d5a` (ADR-0007's amendment of
2026-10-03) the editor shows what automation set, and KEEP's contract is to refuse only while the sound is the one
kept.

- **KEEP compares the sound.** The library remembers the state the current preset had when it last loaded or saved
  it. That is the instance's `StateContext::Preset` tree: the parameters a preset carries (not the bypass, not a
  `NotInPresets` one), the model's own state and the engine version (ADR-0054).
  - After a load, it is a save of what the load left, since a file may carry less than the instance saves, or more.
  - After a save, it is the tree the file was written from. One save serves both, so a value the host moves while
    the file is being written reads as a change, not as the preset.
  - `matchesCurrent()` saves the state again and compares the two trees (`state::Tree ==`). It runs on Control when
    KEEP is pressed. Nothing on the audio path changed.
- **Why the whole state, and not the parameters with the dirty flag.** That version was written first, by the
  framework session, and set aside because of three cases on `main`, read from the code. In each it answers "kept
  already" while the sound has changed:
  - in `main`'s copy of High Wired Nerves, its cable and module edits change its patch without telling the bridge
    (`HighWiredNervesEditor::applyDocumentEdit`). Its own branch has marked them dirty since 2026-10-03 (D-107,
    `2b27f1fd`), and `main` gets that when it lands; any model that changes its own state without telling the
    bridge is the same case;
  - `Instance::changeEngine` moves no parameter and marks nothing dirty;
  - a host that flips High Wired Nerves' generate trigger twice puts the parameter back where it was and leaves a
    new patch.

  The whole-state comparison fails the other way: it keeps an extra copy rather than refusing to keep a changed
  sound.
- **What the comparison asks of a model.** §1 already asks a product to keep session state out of a preset, and KEEP
  now relies on it too. A model that writes into its preset state what changes while it plays is kept again on every
  press while audio runs. `processor::testing::GainModel` is one: it counts the blocks it plays into every state, so
  while it plays a double click keeps it twice. No product on `main` is like that, measured on 2026-10-05 with
  `keel-render --save-state`, which saves `StateContext::Preset`:
  - every model `keel-render` hosts saved the same bytes after 0.02 s as after 3 s of notes or noise. That is
    COLLISION, EARTHQUAKE, High Wired Nerves, the poly synth and six of Keel's own;
  - the control: a cutoff the host automated during the 3 s did show in the poly synth's saved state;
  - Spectral Scrambler is not hosted there, so it was read, not run. It writes its two file paths.
- **The `*` stays a person's unsaved edits.** This is a judgment call, recorded here, and the owner may overturn it.
  - An asterisk after a name marks unsaved changes. Automation is not unsaved: the host keeps it in its project and
    plays it again. A `*` lit by automation would invite Save to write one moment of it into the preset.
  - The host is never told that its own automation changed its project, and the label does not tell the person
    otherwise.
  - Lit by automation, the `*` would show on every preset whenever automation plays, and blink as values pass
    through the preset's own. It could no longer tell a person whether they had changed anything.
  - KEEP asks a different question: is the sound being heard kept yet? So the two can differ. After automation
    alone, there is no `*` and KEEP keeps. After a turn of a knob and back, the `*` stays until a save or a load, as
    after any edit, and KEEP says kept already rather than making a copy.
  - The alternative, a `*` for any difference from the preset, is one condition in `PresetBar::refresh`
    (`|| !library_.matchesCurrent()`). It would cost a save of the whole state on every parameter notification the
    label hears.

## 5. Factory presets

Factory presets are files under the product (`presets/*.keelpreset`) embedded into the product
library at build time, and exposed by the model as `static std::span<const FactoryPreset>
factoryPresets()`; the adapters, the app (`--preset <name>`) and the editor's bar find them
through it (`presets::PresetProvidingModel`, `factoryPresetsOf<M>()`), and the CLAP provider
installs them as files for hosts (`presets::defaultFactoryDirectory`):

```cmake
keel_embed_resources(keel_product_tape_delay NAME tape_delay_presets
  FILES presets/Init.keelpreset presets/Warm.keelpreset)
```

and turned into `presets::FactoryPreset` entries (name from the file name, bytes from the table):

```cpp
namespace table = keel::resources::tape_delay_presets;
for (std::size_t i = 0; i < table::count(); ++i) {
    const table::Entry& e = table::at(i);
    out.push_back(presets::factoryPreset(e.name, e.data, e.size, "Factory"));
}
```

Write them by hand from the schema, or save them from the editor and copy the files in. The
templates ship `Init` (the defaults) and a second preset; the poly synth ships `Init`, `Pluck`
and `Pad`.

## 6. Tests

`keel/presets/tests/presets_test.cpp` (factory and user entries, navigation, save-as and reload
through an instance, rename, the decoders, safe and unique names, the factory table lookups,
tags as categories with `matches` and `categories()`, `save()` keeping a file's metadata, `retag` rewriting a user file's tags in place with the state and the rest of the metadata kept, M34; a preset
written by another product refused through both `loadBytes` and `loadFile` with the patch and its clean state
untouched, while a bare tree and an envelope that names no product still load, M41; since 2026-10-05
`matchesCurrent` against a host's value, the bypass and a preset parameter, a person's edit and the edit
taken back, a save, a rename, a retag and a delete, GainModel's block count, and a host's value landing while
a preset is written; since 2026-10-06 `detach` after a KEEP, with Save writing a new preset and the favourite's
file left byte for byte),
`keel/presets/tests/bank_test.cpp` (2026-10-02: a bank out to a file and back byte for byte, a second
import finding everything here, a changed preset of the same name kept beside the bank's as "`<name>` (2)",
a bank of another product, of a newer version or no bank at all refused with nothing written, one
foreign preset counted out of an otherwise good bank, a damaged preset left out of an export and
counted, and `saveNew` never writing over the current preset's file),
`keel/ui/bind/tests/preset_bar_test.cpp` (the bar's buttons, the modified marker, saving; since
2026-10-02 the owner's order and its spacing, the fold into a menu and down to the five buttons and
back with a title beside the bar left whole, KEEP's names, Favourites and kept-already, a product's own
names, the banks through a host's file dialogs and without them, and where the messages go),
`keel/ui/bind/tests/preset_bar_keep_test.cpp` (2026-10-05, through `processor::testing::Host`'s audio thread:
KEEP after the host's automation alone, kept already through quiet blocks, repeated values, a value moved away
and back, the bypass and a session parameter, a person's edit with its `*` and a turn and back, the model's own
state and an engine change, and the audio thread allocating nothing and reporting nothing to the RT guard;
since 2026-10-06 KEEP, a GENERATE that detaches, then Save: "(no preset) *", a new "Preset", the favourite
unchanged),
`keel/ui/bind/tests/preset_browser_test.cpp` (the browser: rows, loading, save as, rename, delete
with its confirmation, closing by Escape, the button and a press outside; the bar and browser
parting ways; the search and category filters, the counts in the pane, the category field; and since
2026-09-27 its size: every row whole at 686 x 297, 520 x 240, an editor too short for the minimum
and 1029 x 600, the grip's drag, clamps, double click and a press that does not move, the size kept
through a close and into a new editor, and COLLISION's editor drawn at 2x as it opens and after a
drag, with the panel held where the drag left it), `keel/ui/widgets/tests/widgets_test.cpp` (the text field and the list view),
`formats/clap/tests/clap_adapter_test.cpp` (`clap.preset-load` and the preset-discovery factory,
provider and metadata with a fake indexer and receiver), `formats/vst3/tests/vst3_adapter_test.cpp`
(the program list and the program-change parameter, by the controller and by automation),
`keel/processor/tests` (envelopes through `loadBytes`), and the scaffolded products' own tests
(the factory presets load; the matrix in the state).

## 7. Deferred

CLAP sound packs and the invalidation watch file, `IProgramListData` (hosts editing program
data), preset morphing, assets referenced by presets (`state::AssetRef` exists; nothing resolves
it yet), tag suggestions from the library's categories and retagging several presets at once.
