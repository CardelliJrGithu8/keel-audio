# Plugin formats

How a Keel product becomes a plugin bundle, what each adapter translates, and how the result is
validated. Companion to docs/ARCHITECTURE.md §11 (the translation table) and ADR-0010 (CLAP
first, VST3 second, AU third). Products never include an SDK header: they implement a
`processor::Model`, and the adapter for each format does the rest.

## 1. Building a bundle

```cmake
keel_add_clap_plugin(my_product_clap
  MODEL my::Product                      # a processor::Model type
  HEADER my/product.hpp                  # the header that declares it
  OUTPUT_NAME "My Product"               # file name of the bundle
  DEPENDS my::product_library)           # what the model links
```

The function generates the bundle's only translation unit from `formats/clap/entry.cpp.in`
(it includes HEADER and expands `KEEL_CLAP_PLUGIN(MODEL)`), links it with `keel::formats_clap`
and DEPENDS, and writes `<build>/plugins/<Config>/<OUTPUT_NAME>.clap`. On Windows a `.clap`
is a DLL; the macOS and Linux bundle layouts arrive with those platforms (M7, M14). One bundle
exposes one model; the entry's factory advertises one descriptor.

The reference chain builds this way: `formats/CMakeLists.txt` declares
`keel_reference_chain_clap` from `keel::examples::ReferenceChain`, and the adapter test suite
runs its entry through the same factory a host would. The M9 poly synth builds as
`Keel Poly Synth.clap` and `Keel Poly Synth.vst3` the same way (`keel_poly_synth_clap`,
`keel_poly_synth_vst3`); having note ports, it is the bundle the validators' note tests run on
(clap-validator 34 passed / 10 skipped, the SDK validator 47/47).

The adapter also implements `clap.thread-pool` (M10, docs/MULTICORE.md §5): when the host offers
its side, every block carries the host's pool as `Block::workers`, a product's task levels become
`request_exec` calls, and each `exec(task)` runs one task inside a realtime scope of its own.

`keel_add_vst3_plugin()` takes the same arguments and writes the VST3 bundle folder
`<build>/plugins/<Config>/<OUTPUT_NAME>.vst3/`, with the module inside it at
`Contents/x86_64-win/<OUTPUT_NAME>.vst3` on Windows and `Contents/<arch>-linux/<OUTPUT_NAME>.so`
on Linux (KR-07, 2026-12-14). The Linux folder is named the way the VST3 module architecture
table names `uname -m`: `x86_64-linux`, `aarch64-linux`, `i386-linux`, `armv7l-linux`, else
`<CMAKE_SYSTEM_PROCESSOR>-linux`. The macOS layout is unchanged and unchecked: the module in
`Contents/MacOS` still carries the `.vst3` suffix and the bundle has no `Info.plist` (M11, NOT
VERIFIED on a Mac). The test `keel_vst3_bundle_layout` checks the Windows or x86-64 Linux path of
the reference chain's bundle. The generated entry expands `KEEL_VST3_PLUGIN(MODEL)` or
`KEEL_VST3_PLUGIN_WITH_EDITOR(MODEL, EDITOR)` from `formats/vst3/entry.cpp.in`.

### What a module exports

A plug-in module exports its entry points and nothing else (KR-06, 2026-12-14):

| Module | Windows | Linux | macOS |
|---|---|---|---|
| `.clap` | `clap_entry` | `clap_entry` | `clap_entry` |
| VST3 | `GetPluginFactory`, `InitDll`, `ExitDll` | `GetPluginFactory`, `ModuleEntry`, `ModuleExit` | `GetPluginFactory`, `bundleEntry`, `bundleExit` |

Both functions call `keel_plugin_module_exports(<target> <format>)` (`cmake/keel_targets.cmake`),
which does three things:

- It compiles the module's own code with hidden visibility. The whole project already builds
  that way (`keel_configure_project`); this covers a product configured without it.
- On Linux it links with a version script (`global:` the entry points, `local: *`). On macOS it
  links with an exported-symbols list. Visibility alone cannot make the table exact: libstdc++
  marks its templates default, so `std::__format` internals, `from_chars` tables and vtables come
  out of any object that instantiates them. In a Guarded build the guard's `operator new` and
  `delete` came out too, and on ELF an exported allocator can be interposed, so a module could
  have allocated through someone else's. The Windows linker exports only what is marked
  `__declspec(dllexport)`, so Windows needs neither file.
- With tests on, it adds the test `<target>_exports`. That test reads the built module with
  `tools/exports/check_exports.py`, which parses PE, ELF and Mach-O (thin or universal) with the
  standard library alone. It compares the table both ways and fails on any symbol missing or
  extra.

`keel_yyjson` also builds with `yyjson_api` defined empty. Upstream forces it to
`visibility("default")`, which put 39 `yyjson_*` functions into every module.

Before this change the Linux reference chain's `.clap` and VST3 module each exported 83 symbols.
After it, they export one and three. That was measured on modules cross-built from Windows
(docs/BUILDING.md, "Checking the Linux build from Windows"), and no Linux host has loaded them:
NOT VERIFIED on Linux. The Mach-O path was checked on test dylibs linked with `ld64.lld`, not on
a Keel module built on a Mac.

## 2. The CLAP adapter (`formats/clap`)

### Static controller pages (M54-B)

A product can publish hardware-control groupings without depending on a plug-in SDK:

```cpp
static constexpr processor::ControllerPage pages[] = {
    {42, "Performance", "Main", {kCutoffId, kResonanceId, {}, kGainId}},
};
// While constructing the product's static Spec:
spec.controllerPages = pages;
```

Each page has eight slots. `{}` leaves a hole; remaining slots are empty by default. Page IDs are
explicit and permanent: preserve them across renaming/reordering and never recycle them. Parameter
IDs refer to the existing table; declarations add no parameters or state fields. The framework's
`params::kBypassId` may be used when the instance actually adds that bypass. A product supplying a
custom bypass must refer to its own ID instead. Repeating a parameter in several slots/pages is allowed.

Arrays and UTF-8 strings require static storage. Names must be non-empty, sections may be empty,
and both labels must fit 255 bytes plus NUL. `processor::isValid` rejects duplicate/reserved page
IDs, overlong/null labels, empty pages and unresolved/reserved parameter IDs. The CLAP factory
rejects an invalid spec before constructing a processor. UTF-8 correctness remains the product's
text precondition, as with other Spec labels.

The adapter uses the vendored CLAP **1.2.10** stable `clap.remote-controls/2` interface; it does not
advertise the draft alias. `count` and `get` are main-thread calls, asserted through the host's
thread-check interface in Guarded/Debug. They read immutable declarations without locks or allocation.
`get` copies a page, fills holes with `CLAP_INVALID_ID`, and leaves the output untouched on an invalid
index; a null output returns false. The extension pointer remains valid until plug-in destruction.

Pages are permanent device pages (`is_for_preset=false`), so preset loading never changes them and
no `changed` or `suggest_page` notifications are sent. Hosts need not offer a remote-controls
extension. Products with no pages omit this extension; hosts without support keep normal parameters
and automation. VST3 and standalone retain their existing behavior.

PolySynth declares Performance, Oscillator and Envelope pages. Generated effects/instruments have
a Main page. Renderer parameter JSON exposes `controllerPages`, including eight text-ID/null slots,
for tools to inspect. Adapter tests and `scripts/clap_pages_probe.py` exercise the contract; SDK smoke
loads the generated Windows CLAP bundles and compares them with renderer metadata. Supporting DAW
and external-validator acceptance for this addition remain open. See ADR-0029.

### Translation and lifecycle

Vendored headers: CLAP 1.2.10 under `third_party/clap` (MIT, pinned and hashed in
docs/DEPENDENCIES.md), `include/clap` only. The adapter implements the C interfaces directly;
no ecosystem helper library is used, in shipped code or otherwise.

| Keel | CLAP | Adapter rule |
|---|---|---|
| `Spec` id, name, vendor, version, url, description, categories | `clap_plugin_descriptor` | version as `major.minor.patch`; categories map to features (`instrument`, `audio-effect`, `note-effect`, `analyzer`, `synthesizer`, `sampler`, `filter`, `distortion`, `delay`, `reverb`, `utility`, `mixing`, `mastering`) plus `mono`/`stereo`/`surround` from the main output's default layout |
| `Spec` buses | `clap.audio-ports` | one port per bus in Spec order; port id = ordinal in its direction; channel count and `mono`/`stereo` type from the bus's default layout; `IS_MAIN` for `BusKind::Main`; `in_place_pair` from `BusSpec::pairedWith` when the model has `CapabilityInPlace`; a product with an optional bus also gets `clap.audio-ports-activation`, whose `can_activate_while_processing` answers false and whose `set_active` refuses a non-optional port, applies at the next `activate` and reaches the model as `InputBus::active` (§6) |
| `Spec` note ports | `clap.note-ports` | `DialectEvents` = CLAP, `DialectMidi1` = MIDI, `DialectUmp` = MIDI2, `DialectMpe` = MIDI_MPE, for supported and preferred |
| parameter table (with the framework bypass) | `clap.params` | `clap_id` = the `params::Id` hash (stable across versions and reorderings); flags from the Spec flags (`Automatable`, `HostModulatable` as modulatable, `PerNote` as per-note-id/key/channel/port, `Hidden`, `BypassParameter`) and the mapping kind (`Discrete`/`Bool`/`Enum` as stepped, `Enum` as enum); min/max/default in plain values; name and module (group) truncated to the CLAP sizes |
| `ControlBridge` edits | output param value and gesture events | drained inside `process` while active, inside `params.flush` otherwise: per parameter, a gesture begin not yet reported, the latest value, and the end once every gesture on it closed (`ValueStore::drainEdits`; values set between two drains arrive as the last of them, nothing is dropped, and the drain is bounded by the table). An event the host's `try_push` refuses waits for the next block and is counted and logged (it was discarded silently until 2026-09-30); `doNotRecord` sets `CLAP_EVENT_DONT_RECORD` |
| host param value / mod events | `AutomationInbox` points | value and modulation with the note scope (note id, port, channel, key); unknown ids ignored. What `process` and a configured `params.flush` apply reaches Control's listeners - an open editor - at its next poll, through the snapshot `Instance` publishes after each (ADR-0007, amended 2026-10-03); before activation `params.flush` stores the value on Control instead (`setFromHost`), which notifies at once |
| note on/off/choke, note expression | `events::Event` | one to one, including the expression kinds and value ranges; `NoteEnd` from the model becomes `CLAP_EVENT_NOTE_END` |
| MIDI 1.0, MIDI 2.0 | `Midi1`, `Ump` events | raw messages pass through with the port index; sysex is not forwarded yet |
| transport | `events::Transport` | tempo, time signature, beats and seconds positions (the sample position from the seconds timeline when present), loop, playing, recording, pre-roll. `Block::transport` is `process->transport`, the transport at sample 0; a `CLAP_EVENT_TRANSPORT` inside the block becomes a `Transport` event in the stream at its frame, and replaces the block's transport only when its time is 0 (until 2026-09-24 every such event replaced it, so a tempo change at frame 20 made the block report 140 bpm and beat 3.000694 from frame 0). `hasPosition` follows either time line; `hasMusicalPosition` and `hasBarPosition` follow the beats time line only, which carries the bar start, so a seconds-only host reports a position with no quarter notes (since 2026-09-27) |
| `Block::position` | `steady_time` | the host's steady time when it is not negative, else the adapter counts frames |
| `process` return | `clap_process_status` | `Continue`, `Tail`, `Sleep`, `Error` one to one |
| `saveBytes` / `loadBytes` | `clap.state` and `clap.state-context/2` | the binary envelope through the host's streams (short reads and writes handled); preset, duplicate and project contexts map to `StateContext` |
| `presets::loadFile`, `findFactoryPreset` | `clap.preset-load/2` (M16, docs/PRESETS.md) | `from_location` loads a preset file (`.keelpreset`, or any state bytes) or an embedded factory preset by its load key with `StateContext::Preset`, reports `loaded` or `on_error` to the host and marks the project dirty |
| `Definition::factoryPresets`, the user directory | `clap.preset-discovery-factory/2` (M17, docs/PRESETS.md §3) | one provider per bundle: the `keelpreset` file type, the factory presets installed as files under the product's data directory and the user directory as file locations; metadata from the envelopes (name, creator, description, time, tags and the plugin's categories as features) |
| `latency()`, `tail()` | `clap.latency`, `clap.tail` | read after activation; `processor::kInfiniteTail` becomes 0xFFFFFFFF, CLAP's "at least INT32_MAX means infinite", translated by name rather than by the two widths coinciding (the VST3 adapter's `getTailSamples` returns `kInfiniteTail` for it the same way) |
| `RenderMode` | `clap.render` | remembered and applied at the next activation. Every block's `FlagOffline` follows the mode the model was configured with, never one set since. A `render.set` while active that changes the mode asks the host to restart, and the reactivation configures it (since 2026-09-30; found by UnReal Reverb, whose offline designs run inline). Until then, a switch to realtime after a bounce left a model configured Offline under realtime blocks. |
| `HostLink` | host `request_restart`, `request_callback`, `clap.params.rescan/request_flush`, `clap.state.mark_dirty`, `clap.latency.changed`, `clap.tail.changed`, `clap.gui.request_resize` | a resize request (client device-independent pixels) is held to the editor's size policy and asked of the host in device pixels; without an open editor or the host's `clap.gui` it is dropped. Rescans, dirty marks and sizes are told with the control mutex free, and a tail change from the audio thread (below) |
| `Model::serviceControl` (2026-10-03) | `clap.timer-support`, else `request_callback` | the model's own Control work, editor open or not, with the control mutex held:<br>• **With timers.** On a 33 ms host timer, registered at `init` and unregistered at `destroy`. The plug-in offers `clap.timer-support` only to a model that has such work.<br>• **Without timers.** On the `on_main_thread` that `process()` asks for about every 33 ms of audio, one request at a time. So it runs only while the host processes |
| edits made on the main thread (2026-10-03) | `clap.params.request_flush` | after an editor's tick or the model's tick, while edits wait, the plug-in asks the host for a flush (clap/ext/params.h, "Turning a knob on the Plugin interface"). A host that is not processing then hears them through `params.flush`. Before this, nothing asked: an edit made while a host was stopped waited for the next processed block |
| thread roles | `clap.thread-check` | Control entry points assert the host's main thread in Guarded and Debug builds |

Lifecycle: `activate(sample_rate, min_frames, max_frames)` configures the instance with every
bus at its default layout and activates it - through `Instance::configureIfChanged`, so a
reactivation with the same rate, bounds, render mode and port activation keeps what the model built
and only resets its signal state (2026-09-24; Bad Memory's learned memory was emptied by every
reactivation until then); `deactivate` deactivates; `start_processing` and
`stop_processing` only gate `process`; `reset` resets the instance; `destroy` deactivates if
needed and deletes the plugin. `process` enters a realtime scope (`rt::RealtimeScope`) per
block, so the guard and the thread registry see the host's audio thread exactly as the offline
host and the tests do.

A latency the model reports through `Configure::link` (`processor::ModelLink`, from either role):
`process` and the active `params.flush` see `Instance::serviceRequested()` and call
`request_callback` once; `on_main_thread` runs `Instance::service()`, which tells the adapter's
`HostLink::latencyChanged`; since `clap.latency` lets the latency change only while the plug-in is
being activated, the adapter then asks for `request_restart`, and calls `clap.latency.changed`
from inside the `activate` that follows, where the new latency also makes the instance configure
again. Until 2026-09-24 `latencyChanged` called `clap.latency.changed` at once, which the extension
does not allow.

**No call to the host under the control mutex** (2026-12-07, the CLAP twin of the VST3 fix of that day,
section 5). A host may pump its message loop inside any main-thread call it receives, which fires the
plug-in's timer and `on_main_thread` on the same thread, and both take the non-recursive
`Instance::controlMutex()`. Until then `params.rescan` (a state or preset load), `state.mark_dirty` (an edit
in the model's own tick or in a save that services it), `latency.changed` and the state stream's `read` and
`write` were called with the mutex held, and a host that pumped there ended its process on the mutex's
verification. Now a rescan, a dirty state and an editor size are owed (`Plugin::tellHost`, atomics, no lock
of their own since each merges with the last) and told by `Plugin::deliverToHost`: on the main thread, with
the control mutex free, never re-entered. One of the adapter's own entry points that holds the mutex tells
them as it lets go; anywhere else the host is asked once for `request_callback`, and `on_main_thread` tells
them (or the editor's next tick). `latency.changed` is told inside `activate` after the lock, which is still
"being activated". The stream is read and written outside the lock. The timer and `on_main_thread` try the
mutex and skip their locked work while it is held, and `on_main_thread` asks for itself again when it could
not poll. `tail.changed` is `[audio-thread]` in `clap/ext/tail.h`: a tail change is told from the next
block, where it used to be called on whatever thread reported it. Called directly, because
`clap/host.h`, `ext/params.h` and `ext/gui.h` make them thread-safe and the host serves them later:
`request_restart`, `request_callback`, `request_flush`; `request_resize` is reached only from the editor's
own paths, which hold nothing. The rescan flags are the narrowest that cover `processor::ParameterRescan`:
`RescanValues` is `CLAP_PARAM_RESCAN_VALUES` alone (the names and text are the table's); `RescanText` adds
`TEXT | INFO`; `RescanInfo` and `RescanAll` are `CLAP_PARAM_RESCAN_ALL`, which `clap.params` allows only
deactivated, so an active plug-in asks for `request_restart` once and tells it from `deactivate`; no flag
is `VALUES | TEXT`, as before. Tests: the eight `clap_*` tests named in STATE.md's review log of 2026-12-07.
NOT VERIFIED in a CLAP host.

**What a block could not hold is reported, and the realtime log reaches the log** (both adapters,
since 2026-09-27). The event stream holds 1024 events a block and the automation inbox its own
capacity; both count what they drop, and nothing read those counts. After a block whose counts rose,
`process` writes one realtime log line (`rt::RtLog`, nothing formatted on the audio thread) naming
how many were dropped in the block and since the plug-in was created, and the main thread writes it
to the log: CLAP's `on_main_thread`, which `process` now also asks for while a record waits, drains
the process thread's log and each host worker's, and VST3's UI-thread tick drains the process
thread's. Before, nothing drained any plug-in's realtime log, so every record a plug-in wrote was
lost. A note off at the end of a flood still reaches the model (events::Stream's release rule,
ADR-0006): the CLAP test floods 1101 events, 77 are dropped, and the model answers the note off.

`clap.gui` (M6d; resizable since M64, docs/adr/0047-resizable-editors.md): Win32 embedded editors.
`create` builds the product's `ui::Editor` with a renderer and fonts at the size the instance
recorded; `set_parent` embeds a window under the host's HWND at the parent's DPI; sizes are physical
pixels, `set_scale` answering sizes asked before `set_parent` and the window's monitor after it;
`can_resize`, `get_resize_hints`, `adjust_size` and `set_size` follow the editor's `ui::SizePolicy`;
a 30 Hz timer polls parameters and meters.
Not yet: floating windows, Cocoa, audio-port configurations and layout negotiation beyond the
default layouts (a host proposing other layouts gets the defaults), sysex output, voice info.
The host's thread pool and 64-bit audio buffers are implemented: the ports advertise
`CLAP_AUDIO_PORT_SUPPORTS_64BITS`, and a host may choose the width per port and per block.

## 3. Validation

Three layers, cheapest first:

1. `formats/clap/tests/clap_adapter_test.cpp` drives the entry, the factory and every
   extension through an in-process fake host, with the realtime probe around `process`.
2. `keel-render --validate <model>` (tools/README.md) runs the host simulations, a guarded
   render under two block plans compared bit for bit, and reports host-link traffic. A model with a
   note input is played notes during the render (since 2026-11-13; before, an instrument was compared
   on silence), and two silent renders are reported as a check not made.
3. `scripts/validate_vst3.py <bundle.vst3>` runs the VST3 SDK's validator (section 5).
   **Both validators are installed on the development machine**, at
   `%LOCALAPPDATA%\keel-tools\vst3sdk\build\bin\validator.exe` and
   `%LOCALAPPDATA%\keel-tools\clap-validator\clap-validator.exe`. Both scripts also search
   `%LOCALAPPDATA%\Packages\Claude_<id>\LocalCache\Local\keel-tools\`, where the folder physically is, for a
   process outside the Claude desktop app (which does not see the first spelling - CLAUDE.md, "The sandbox");
   inside the app the two spellings are one file, same volume and file id (checked 2026-09-23). A
   "no validator found" lists every candidate in the order it is tried, each with what was there. **Why a session got that message on 2026-09-21 and
   shipped a build unvalidated is not known**: nothing recorded the paths. Two explanations were measured and
   refuted on 2026-09-23 - the app's folder virtualization (one file, two spellings, as above) and a lookup
   on the PATH alone (the message printed is the script's own, which reaches the keel-tools search) - which
   leaves LOCALAPPDATA unset or the folder unreadable in that process. The paths now printed are what would
   have settled it. Use the scripts rather than the executables: the CLAP one also knows which two tests
   clap-validator 0.4.1 cannot pass on Windows.
4. `scripts/validate_clap.py <bundle>` runs the external CLAP validator (`clap-validator`,
   MIT, not vendored: it looks at `KEEL_CLAP_VALIDATOR`, `--validator`, the PATH and
   `keel-tools\clap-validator\` in both places above) and prints how to get it otherwise. Result for
   `Keel Reference Chain.clap` with clap-validator 0.4.1 (2026-09-04, MSVC and clang-cl Release
   bundles): 44 tests, 31 passed, 0 failed, 0 warnings, 13 skipped. The skips are structural:
   a Unix-only test, the preset-discovery factory, tests that need audio or note
   input ports (the reference chain is an instrument without inputs), and the
   `audio-ports-activation`, `audio-ports-config` and `configurable-audio-ports` extensions this
   version does not implement. Manual checks in two hosts complete the milestone's definition
   of done.

   The validator's first run failed `param-set-events` and `param-set-no-cookies`: it sets
   values through `params.flush` on a plugin it never activates, and the adapter had routed
   flush through the pipeline, which does not exist before configuration. Every main-thread
   entry point (parameters, state, flush) must work on a plugin that was only created; host
   values delivered before configuration go straight into the value store
   (`ControlBridge::setFromHost`), editor edits still go out.

**What the validators configure.** Both external validators sweep the sample rate far past anything a person
mixes at, and a model that refuses to activate at a rate it does not like fails them (COLLISION, 2026-09-17: two
failures that had nothing to do with the feature under test, and which were the same defect seen at both ends of
one list). The rates, read from the tools rather than inferred:

- **VST3**, the Process Format test, in this order (`public.sdk/source/vst/testsuite/processing/processformat.cpp`,
  SDK 3.8.1): 22050, 32000, 44100, 48000, 88200, 96000, 192000, 384000, then 1234.5678, 12345.678, 123456.78 and
  1234567.8 Hz. The extremes are what catch a model: 1.2346 kHz and 1.2346 MHz.
- **CLAP**, `process-varying-sample-rates` (clap-validator 0.4.1, `clap-validator list tests`): "rates ranging from
  1kHz to 768kHz, including fractional rates".

So a model must survive roughly 1 kHz to 1.2 MHz. It accepts every rate a host offers; a part of it whose design is
rate-bounded degrades or passes audio through instead of refusing (docs/DSP_DESIGN.md section 1).
`keel-render --validate` does not sweep rates that far, so this is a failure that only the external validators find.

The CLAP adapter offers `clap.audio-ports-activation` only to a product that declares an optional bus, so a
plug-in without one - the reference chain above - still shows that extension among the validator's skips.

## 4. The standalone adapter (`formats/standalone`) and the app shell (`app`)

The standalone adapter is a host, not a plugin: `formats::standalone::Host` owns the device
manager, one audio stream, one MIDI input and output and the `Instance`, configures the
instance from the stream's format, turns MIDI into events with estimated frame offsets (a channel's
bend as a channel-wide tuning at the range the product's note port declares, and as the raw message
instead for a port that sets `ChannelVoice::RawOnly`, ADR-0055; a controller as the raw message), runs a
free-running transport, forwards outgoing events to the MIDI output, and implements `HostLink`
(restart requests reopen the stream from `idle()`, `stateDirty` feeds the session's dirty flag,
resize requests reach the window shell, which is resizable within the editor's size policy and
records the size in the session). Every `idle()` also runs the model's own Control work
(`Model::serviceControl`, since 2026-10-03), window or none. Sessions are the Project state as JSON. The `app`
module turns a model into an executable through `keel_add_standalone_app()`: a command line and
a JSON configuration choose devices, rate, period, channels, exclusive mode, MIDI ports, tempo
and the session file; the product's editor runs in a window when the UI is built, a headless
loop otherwise. Design, measurements and the verification list are in docs/DEVICES.md §6 and
§7; the reference chain ships as `keel-reference-chain` (tools/README.md).

**Settings and the input switch** (2026-09-25, asked by Spectral Scrambler, KEEL_AUDIT.md §2.5). In a
window, the app lays a settings sheet over the product's editor: output and input device, sample
rate, buffer, exclusive mode, MIDI input and output, and for a model with an audio input a switch
that says whether the input reaches it. The window's own menu (its title bar's) and Ctrl+, open it,
whatever has the focus in the editor (`ui::platform::Window::addMenuCommand`,
`WindowListener::onKey`); the sheet is built from Keel's widgets as the scene root's last child, so it
lies above the editor and changes nothing of it. `app::DeviceSettings` is the controller behind it,
with no UI of its own: every choice is applied at once, one the device refuses leaves the previous
stream or port running and shows on the sheet's status line, and one it accepts is kept in the
settings file - `--config`'s file, or else the product's own,
`<per-user data>/<vendor>/<product>/Standalone.json` (`app::settingsFileFor`), read at start and never
written at exit. What that file kept must not keep the application from opening, because the sheet is
the only place it can be repaired: a kept device that is no longer there gives way to the default one,
then the kept format to the device's own, and the sheet's status line says what was refused
(`app::openStartStream`, 2026-11-12; until then an interface unplugged since the last run stopped the
application before it had a window). A device or a format named by a flag on the command line still
opens as named or fails with an exit code, as does every headless run. The switch is `formats::standalone::Host::setInputEnabled`: off, every input bus
carries silence with its constant bits set while the device keeps running, so switching is immediate.
It starts off in a window when the model has an audio input, so an effect never opens by feeding the
speakers back into the microphone; the title then says the input is off and how to change that.
Switched on with no input device named, the platform's default input is opened and named in the
settings. A headless run feeds what `--input` names, as before; `--input-on` and `--input-off` set
the switch either way, and the settings file keeps it once set (`Config::inputEnabled`).

**The input's channels are dealt out** (2026-09-25, asked by COLLISION). The main input bus takes the
device's input channels from the first, as many as its layout holds, and every other input bus - a
sidechain - takes what is left, in Spec order: a four-channel interface keys a stereo product's
sidechain from channels 3-4, and a three-channel one feeds it channel 3 as mono. A bus the device cannot
reach hears silence with its constant bits set, as the unrouted bus of ADR-0049 does. Because silence on
a sidechain looks the same whether the key is quiet or the bus is unreachable, the app says which it is,
at start and on the settings sheet (`formats::standalone::Host::inputFeeds`, `app::describeInputFeed`).

## 5. The VST3 adapter (`formats/vst3`)

On Windows, the VST3 view receives keyboard input through the host's `IPlugView::onKeyDown/onKeyUp` callbacks. The adapter converts virtual keys, modifiers and UTF-16 text, preserves repeat/release events and returns handled only when the scene consumes the event. `Scene::dispatchKey` exposes that result while `Scene::key` retains its existing void API. `WindowOptions::hostKeyboard` defaults false; VST3 opts in to avoid taking native keyboard focus or processing duplicate WM_CHAR/WM_KEY input. CLAP and standalone keep native input. Focus loss releases held keys and clears text/pointer focus. The host-forwarded typing fixture exercises text, selection/deletion, Unicode, unused shortcuts, repeats and blur; actual DAW typing still requires host acceptance. This is not IME support.

Vendored: the `pluginterfaces` repository of the VST3 SDK at 3.8.1 (build 84) under
`third_party/vst3/pluginterfaces` (MIT since SDK 3.8; pinned and hashed in
`third_party/vst3/MANIFEST.json`). Only the interface headers and four base translation units
(`FUID`, the core interface ids, string helpers) are compiled; the SDK's helper library
(`public.sdk`, `base`) is not used (ADR-0010). The interface ids the adapter names are defined
in `formats/vst3/src/iids.cpp`.

Decisions, as options with the choice:

- **Object model.** A: one object implementing `IComponent`, `IAudioProcessor` and
  `IEditController` (chosen); B: separate component and controller objects connected through
  `IConnectionPoint` messages. A keeps one `Instance` and one parameter store, which is what the
  format-neutral `ControlBridge` assumes; `getControllerClassId` returns `kResultFalse` and hosts
  query the component for the controller, as the SDK's own single-component class does. The cost
  is that the controller's `setState`/`getState` are the component's (a host that stores both
  stores the state twice, harmlessly), and that hosts running the controller in another process
  fall back to loading the whole plug-in there.
- **Parameter ids.** The `params::Id` hash folded below `0x7F000000` (VST3 ids are 31-bit); the
  hidden MIDI controller parameters live above it. A fold collision inside one table is asserted
  at construction and would need a different id text; none exists in the framework's tables.
- **MIDI controllers.** VST3 does not deliver controllers to the processor; the host maps them to
  parameters through `IMidiMapping`. The adapter exposes one hidden, non-automatable parameter
  per event input bus, channel and controller (0..127, after-touch, pitch bend: 2 080 per bus),
  turns their changes back into raw MIDI 1.0 events for products whose note port speaks
  `DialectMidi1`, and synthesises per-note expression from the channel ones for the notes sounding
  on that channel (pitch bend as tuning over the default two-semitone range, after-touch as
  pressure), which is how MPE arrives from hosts without note expression (ADR-0010). A note that
  starts under a held bend or pressure starts with them, as `keel/events/mpe.hpp` says it must: the
  held values arrive at the note's frame just after its note on, sent only when away from their
  defaults, and a value the host set earlier in the same block, which the adapter reads after the
  events, arrives at that frame after them and wins. Until 2026-09-27 such a note got neither, and
  a bend moved earlier in the block than a note's start never reached it (asked by Velocity Magnet,
  found by reading; the test that now fails without either half prints the order). **So a product
  whose note port speaks `DialectMidi1` receives a channel's bend twice**: as the raw MIDI 1.0
  message and as a tuning expression on every note sounding on that channel. Take one of them, never
  both, or the bend doubles. Two products found this for themselves on 2026-09-27: Virtual Theremin
  takes one copy (its D-009), and Chaos Engine treats a tuning event as an absolute offset.
  **Since 2026-10-05 a port can ask for one form (ADR-0055).** With `NotePortSpec::channelVoice` set to
  `ChannelVoice::RawOnly` it gets a channel's bend and pressure as the raw messages only, here and in
  every format, and the host's own note expression and poly pressure still arrive as expressions: the
  setting for a product that applies its own bend range, or follows genuine per-note tuning as well.
  A port that keeps the copy may declare the range it is made at, `NotePortSpec::bendRangeSemitones`
  (two by default). EARTHQUAKE follows both copies and so bends by its Bend Range plus two semitones in
  a VST3 host (by reading, NOT VERIFIED in one); the setting is its to make.
- **Note expression.** Volume (linear 0..4 against the SDK's `20 log(4 n)` dB), pan, tuning
  (normalized 0.5 = 0 semitones, ±120), vibrato, expression and brightness are advertised through
  `INoteExpressionController` on the note input bus, with value/text conversion; poly pressure
  events arrive as pressure expression; `INoteExpressionPhysicalUIMapping` maps X to tuning, Y to
  brightness and pressure to expression for MPE controllers.
- **State contexts.** `IStreamAttributes` on the host's stream names the purpose: `Project`
  (and streams without attributes) load and save as `StateContext::Project`, every other state
  type as `Preset`. No adapter passes `StateContext::Undo`: that is the editor's own history's.
- **Edits.** Editor edits reach the host through `IComponentHandler::beginEdit/performEdit/endEdit`
  on the main thread (VST3 forbids reporting edits from the audio thread), coalesced per parameter
  as CLAP's are. `HostLink` maps to `restartComponent` (latency, layouts, parameter rescans) and
  `IComponentHandler2::setDirty`. A rescan of values alone (`RescanValues`) is `kParamValuesChanged`
  alone; anything more, or no flag, adds `kParamTitlesChanged`.
- **No call to the host under the control mutex** (2026-12-07; KEEL SUPPORT of that date from the
  Cardelli's Synthesizer chat). A host may pump its message loop inside any call it receives, which
  runs the adapter's tick again on the same thread, or wait inside one for a thread of its own that is
  in `getState` or `setState`; with the non-recursive mutex held, the first ended Live's process and
  the second hung its UI thread. Every edit, restart, dirty mark and resize request is owed first and
  told by `Plugin::deliverToHost`: on the thread that initialised the plug-in, with the control mutex
  free, never re-entered (what a call owes in turn is told by the same delivery, after it), in the
  order owed. A request made on another thread (a `setState` on the host's engine thread) is answered
  at the UI thread's next tick. The ticks try the mutex and skip their locked work while another
  thread holds it. `setState` reads and `getState` writes the host's stream outside the mutex.
  Tests: `vst3_a_host_that_pumps_messages_inside_a_handler_call_is_never_called_under_the_control_mutex`,
  `vst3_a_host_that_waits_inside_a_handler_call_for_a_thread_in_getstate_does_not_deadlock`,
  `vst3_the_ui_threads_tick_skips_rather_than_waits_while_another_thread_holds_the_control_mutex`.
  NOT VERIFIED in Live.
- **Echoes of those edits** (2026-09-30, `formats/vst3/src/echo_filter.hpp`). A host sends a reported
  value back to the processor as a parameter point in a later `process` call, while the editor's
  value has long reached the audio side through the value store. Applied as a host value, that echo
  reverted a newer edit to an older one until its own echo came: the tail of a drag, and two quick
  presses of High Wired Nerves' Generate counted as four. The adapter records each value just before
  `performEdit` reports it, and the audio thread drops a host point that equals a value still waiting
  for its echo, with every older one; a value it never reported is the host's own (automation, an edit
  in the host's interface) and applies, and clears what waits. A record the host never answers is
  forgotten after a second of processing, and every record at activation.
  `vst3_a_host_echo_of_an_edit_never_reverts_a_newer_one` drives a fake host that echoes 1 to 16 blocks
  late: with the filter off, 66 of 192 configurations reverted (for up to 57 blocks) and 33 heard a
  press other than once; with it, none. **NOT VERIFIED:** Live's own echo latency, whether it
  coalesces echoes, and whether it ever answers through `setParamNormalized` instead (that path stores
  the value as the host's and is not filtered).
- **Main-thread work without an editor** (2026-09-24, formats/vst3/src/main_thread.hpp). VST3 gives a
  plug-in no main-thread callback, and until then Keel's only main-thread work ran from an open
  editor's timer: a program change the host automated was stored for a main thread that never ran,
  and never applied with no editor open, and a latency a model reported could not reach the host.
  Now each plug-in object attaches from `initialize()` - which a host calls on its UI thread - to a
  thread timer on that thread (one per thread, 33 ms) that runs, while the thread pumps messages, the
  pending program change and edits to the host and then `Instance::service()` (outside the instance's
  mutex, since a host may reactivate the plug-in from inside `restartComponent`). Since 2026-10-03 each
  tick first runs the model's own Control work (`Model::serviceControl`, under the mutex), and its edits
  go to the host in the same tick: Virtual Theremin's camera moves its hands with no editor open. `terminate()`
  detaches it, and the last detach on a thread kills the timer there; a host that terminates on
  another thread than it initialised on, which VST3 does not allow, leaves the timer to kill itself
  at its next tick, with the module pinned so its code is still mapped. `pumpMainThread()` runs the
  same work at once, for tests and for a host whose thread pumps no messages. Measured in
  keel_formats_vst3_tests: the host was told of a latency after 73 ms of the thread's message loop,
  and an automated program change applied after 76 ms, with no editor and no pump. NOT VERIFIED in a
  real host (Live).
- **Activation.** `setActive(true)` configures through `Instance::configureIfChanged`: a
  reactivation with the same rate, block size, render mode, arrangements and bus activation keeps
  what the model built and resets its signal state. A latency change needs a configure all the same:
  the host deactivates and reactivates after `restartComponent(kLatencyChanged)`, as the SDK says it
  must, and asks `getLatencySamples()` afterwards.
- **View.** `createView("editor")` returns an `IPlugView` with `IPlugViewContentScaleSupport`;
  `attached` embeds the editor's Win32 child window at the size the instance recorded. Sizes are
  physical pixels, the host's content scale answering `getSize` before `attached` and the window's
  monitor after it. `canResize`, `checkSizeConstraint` and `onSize` follow the editor's size policy
  (M64, docs/adr/0047-resizable-editors.md); the product's resize requests and monitor changes go to
  the frame's `resizeView`, and a host that accepts one without calling `onSize` still gets the
  editor at the size it accepted. Keyboard events are left to the host. **The view's timer holds
  `Instance::controlMutex()` around `Editor::poll`, and so around a product's `onPoll`**, then queues
  the editor's edits and tells the host after releasing it; CLAP's timer and the standalone app hold nothing there, since every
  Control call they make is on the main thread. Editor code never takes the control mutex: in VST3
  its thread already holds it. LODESTONE 0.3 did, and crashed Live with nothing but
  `std::system_error` to go on (Codex, 2026-10-02); since 2026-10-05 `base::Mutex` names the mistake.
- **Class id.** Derived from the Spec id text (four FNV-1a words packed like `INLINE_UID`, so the
  string form is the same on every platform). Changing a product's id text changes its class id.

| Keel | VST3 | Adapter rule |
|---|---|---|
| `Spec` id, name, vendor, version, categories | `PClassInfo2` / `PClassInfoW` | class id from the Spec id; category `Audio Module Class`; sub-categories `Instrument|Synth`, `Fx|Filter`, … from the category flags; version `major.minor.patch`; SDK version string from the vendored headers |
| `Spec` buses | audio buses (`getBusInfo`, `activateBus`, `setBusArrangements`) | one audio bus per Spec bus; `kMain`/`kAux` from `BusKind` (a `Sidechain` bus is `kAux`); `kDefaultActive` unless optional; `activateBus` applies at the next `setActive(true)` and reaches the model as `InputBus::active` (§6); arrangements through `processor::negotiate` (accepted, countered with the nearest supported layouts, or rejected) while inactive |
| `Spec` note ports | event buses (16 channels) | note events, poly pressure and note expression in; notes, controller messages (`LegacyMIDICCOutEvent`) and note expression out; `NoteEnd`/`NoteChoke` have no VST3 form. An instrument declares at least one input port: Ableton Live 12 refuses to create an instrument-category class with no event input bus - its log says so - and the SDK validator passes one, so `processor::isValid` refuses the Spec first and the factory refuses a Spec that fails it (docs/hosts/README.md, 2026-09-18) |
| parameter table (with the framework bypass) | `ParameterInfo` | title, short title, units; `stepCount` from the mapping (`Bool` 1, `Discrete`/`Enum` steps − 1); `kCanAutomate`, `kIsHidden`, `kIsBypass`, `kIsList`; normalized ↔ plain through the mapping; text through the store's format/parse |
| `ProcessData` | `Block` | 32-bit buffers viewed in place, 64-bit buffers converted through scratch (below); a host may pass one buffer as a channel's input and its output, which a model sees only if it declares `CapabilityInPlace` - for any other the instance copies that input first, and the bypass takes its dry signal before the model runs either way (2026-10-05); silence flags in as constant masks, out for constant-zero channels; `numSamples == 0` is a flush (points apply at once, the model's `flush` runs); parameter changes in either reach an open editor through the snapshot `Instance` publishes after both (ADR-0007, amended 2026-10-03), whether or not the host also calls `setParamNormalized`; the block position from `continousTimeSamples` (steady) or the adapter's own count; offline and prefetch modes as flags |
| `ProcessContext` | `Transport` | tempo, time signature, musical position and bar, cycle, playing/recording/looping; `projectTimeSamples` always, so `hasPosition` is always true; the musical position only under `kProjectTimeMusicValid` (`hasMusicalPosition`) and the bar start only under `kBarPositionValid` (`hasBarPosition`), which the host states separately - until 2026-09-27 neither flag reached a model, and a ppq of 0 could not be told from the downbeat of a song (asked by Velocity Magnet); requirements declared through `IProcessContextRequirements`. Which instant ppq describes when the host compensates a plug-in's latency is NOT VERIFIED: it takes a measurement in a real host |
| `IUnitInfo` | one root unit; since M17 a program list ("Factory presets") over the model's factory presets, with a program-change parameter ("Preset", the last parameter: a list, automatable) that loads the preset on the main thread (docs/PRESETS.md §3). M47 answered `getProgramInfo` for the four attributes a Keel preset actually records - `kName` (its name), `kInstrument` (its category, read from the preset's own tags through `presets::categoryOf`, so "Pad" rather than the origin word "Factory"), `kPlugInName` and `kPlugInCategory` - and nothing else: a host asking for a musical style no preset declared is told nothing rather than something plausible | hosts show the list as the plugin's presets |
| `IProgramListData` | M47: `getProgramData` writes a program's state in the form `IComponent::setState` reads, so a host can keep or export a factory program without loading it first; `programDataSupported` is true for the one list; `setProgramData` returns `kNotImplemented` | a factory program lives in the binary: there is nowhere to put a replacement, and a host told one had been stored would find the old program at the next load. A person's own version of a preset is a user preset (docs/PRESETS.md) |

Validation: the in-process fake host (`formats/vst3/tests/vst3_adapter_test.cpp`: 14 suites
covering the factory, buses and arrangements, parameters and MIDI mapping, processing with
parameter queues, events both ways and transport, silence flags, 64-bit blocks against the
32-bit path, the sample-size contract, state with attributes, edits and host requests, note
expression, the program list with its data and attributes, the reference bundle and the view,
with the realtime probe around `process`), and the SDK's validator on both built bundles:
`Keel Reference Chain.vst3` and `Keel Poly Synth.vst3`, validator from SDK 3.8.1 (2026-09-09,
MSVC Guarded): 47 tests passed, 0 failed, of which the 14 in its Double Precision (64 bit)
suite now process audio rather than returning early on a refused sample size.
The validator is built once from the full SDK under `%LOCALAPPDATA%\keel-tools\vst3sdk` and
found by `scripts/validate_vst3.py`. Manual checks in two real hosts complete the milestone.

Not yet: `IMidiMapping2` (MIDI 2.0 controllers), `IMidiLearn`, keyswitches,
`IPrefetchableSupport`, `IAudioPresentationLatency`, context menus, data
exchange, compatibility ids, the macOS and Linux bundle layouts.

### Bundle metadata (M54, first slice; 2026-09-11)

Native Windows builds now produce `Contents/Resources/moduleinfo.json` when a
`keel_add_vst3_plugin()` target links. The tool reads the completed binary's factory: the
processor `Spec` remains the source of product identity, with no parallel CMake/JSON manifest
to maintain. The output describes the single class this adapter actually exposes, including its
canonical class ID, Unicode name/vendor, version, categories, flags and cardinality. The module
name is the bundle executable's basename, which the helper keeps equal to the bundle name.

The file is strict UTF-8 JSON, a subset of the JSON5 format documented by
[Steinberg's module metadata specification](https://steinbergmedia.github.io/vst3_dev_portal/pages/Technical%2BDocumentation/VST%2BModule%2BArchitecture/ModuleInfo-JSON.html).
It lets a host inspect the class metadata without loading the component. There are no declared
replacement-class relationships or snapshots yet. ADR-0026 records the choices and limits.

`keel-vst3-info` is a separate build process: it loads the DLL, calls `InitDll`, queries factory
metadata, releases the factory, calls `ExitDll` and unloads. It never creates a processor or editor.
Unicode conversion is strict and reflects the factory's ABI limits; invalid or truncated UTF-8
in factory fields fails generation instead of becoming a malformed metadata value. Output is
replaced only after a complete temporary-file write, and identical content preserves its timestamp.

Every product with tests enabled gets a `<target>_moduleinfo` CTest. To check manually:

```
<build>/tools/Guarded/keel-vst3-info --check "<bundle>/Contents/x86_64-win/<name>.vst3" "<bundle>/Contents/Resources/moduleinfo.json"
```

Check mode compares the canonical generated bytes with the factory and writes nothing. Omit
`--check` to regenerate stale metadata. A missing metadata file is also recreated when building
the individual plug-in target with Ninja; unchanged subsequent builds do no work. Generator
changes trigger relinking and regeneration. `keel package` includes the metadata and records it
in the archive's file manifest.

`KEEL_VST3_MODULEINFO` defaults on for Windows, independently of `KEEL_BUILD_TOOLS`. Generation
requires native execution; an explicitly enabled cross-build fails with a diagnostic. Set it off
to cross-compile, then generate/check the metadata on the target machine before distribution.
This helper has no macOS/Linux loader yet; the option defaults off there. Turning it off does not
remove a previously generated JSON file: that file must still be regenerated or removed before
packaging. Metadata checking is not a replacement for the external VST3 validator or real-host tests.

For clang-cl AddressSanitizer builds, the build step and its CTest select the compiler's LLVM runtime
directory before launching the generator. This avoids loading Visual Studio's incompatible ASan DLL
when `vcvars` places it earlier on PATH. Manual invocations need that same runtime ordering.


## 6. Input buses: what a model reads (ADR-0049)

Hosts differ in how they present an audio input a plug-in declares but nothing feeds. CLAP may pass
a port with null buffers, VST3 may keep the channel array of a deactivated bus with null sample
pointers, hand over fewer buses than the plug-in has, or supply fewer channels than the arrangement,
and Ableton Live leaves a sidechain bus inactive until somebody chooses a source. Rather than teach
each adapter and each product the same lesson, `processor::Instance::process` normalises the block's
inputs once, before the model runs:

- **Every configured input bus is present**, in Spec order, whatever the host passed.
- **Every bus has its configured channel count** over the block's frames. A view is never empty and
  never narrower than the negotiated layout, so a model reads a sidechain without branching on its
  width.
- **Whatever the host left out is silence the framework owns**: a deactivated bus, a missing bus, a
  channel the host did not supply, a null channel pointer. Those channels' constant-mask bits are
  set, and the silence is exact.
- **`InputBus::active` is the bus's activation state from `Configure`**, fixed between `activate`
  and `deactivate`, not a per-block statement about routing. `active == false` means the host has
  not activated the input; `active == true` with silence may simply mean nothing is routed to it.
  Neither is an error.
- **The host's constant mask is passed through** for the channels it did supply: it is a hint
  (CLAP's word), not a promise, and a model may still read those samples.
- **Input audio is not sanitised.** A model that reads a sidechain must survive non-finite samples
  and keep no state a single NaN would poison (ADR-0049 rule 7); the conformance template feeds it
  NaN and infinity.

The adapters therefore report what they know - the activation state they track, the host's pointers,
channel counts and masks - and never invent silence of their own. `Spec` validation enforces what the
formats can express: at most one main bus per direction and first in its direction, `BusKind::Sidechain`
on inputs only, and `optional` on non-main buses only.
