# Host validation evidence

This ledger separates automated model and validator checks from real DAW evidence. The first real-host
run happened on 2026-09-17 and is recorded below; no entry here establishes editor, device or Mac
compatibility, and the [Ableton Live 12 checklist](ableton-live-12-windows.md) is not yet completed
step by step.

## Real-host runs

### 2026-09-17 - Ableton Live 12, Windows, VST3, revision `dd093f4` (first ever)

The owner loaded the four Release bundles from the `Keel host tests` folder beside this checkout.
Reported by the owner, before the checklist's numbered steps were worked through:

| Plug-in | Editor? | Reported | Assessment |
|---|---|---|---|
| Keel Poly Synth | yes (Reflow) | Opens and appears to work; the output meter "goes in and out" and does not display well | **Loads; meter defect open.** The `Meter` widget does have ballistics (40 dB/s decay, 1.5 s hold) computed in `tick(now, dt)` from the window's 33 ms timer, so the suspect is tick delivery or `dt` inside an embedded host window, not missing ballistics. Not yet reproduced |
| Keel Reference Chain | yes (Zoom) | "This VST3 plugin could not be opened" | **Real failure. Cause named by Live's own log on 2026-09-18**: an instrument-category plug-in with no event input bus. See the second 2026-09-18 entry below |
| Keel Spectral Freeze | **no editor** (M12) | "Could not open and did nothing" | Expected for a plug-in with no editor; the run sheet had not said so, and was corrected. To be re-checked as an effect with audio through it |
| Keel Granular Sketch | **no editor** (M12) | Loads blank, nothing opens | **Expected**: correct behaviour for a plug-in with no editor. Not a defect |

What was established the same day, in this repository:

- The VST3 SDK validator was run against the owner's exact four bundles: **47 tests passed, 0 failed
  for each**. Loading, the factory, parameters and audio processing are therefore sound. The validator
  never creates or attaches an editor view, which is why it agreed while Live did not - a coverage gap
  this ledger's "Remaining acceptance work" already named.
- `keel_formats_vst3_tests` does attach the zoom editor (Reference Chain's policy) to a real `HWND` and
  passes on all four legs, so the editor code works **in one process with one copy of the code**.
- **Proven and fixed the next day** (see below): `keel/ui/platform/src/windows/win32_window.cpp`
  registers a single process-global window class `"KeelWindow"` with `hInstance = GetModuleHandleW(nullptr)`
  - the **host executable's** instance, not the plug-in DLL's - guarded by a per-DLL `static bool` and
  ignoring `RegisterClassExW`'s return value. Keel links statically, so every bundle in a host's process
  carries its own copy of that code and its own guard. The second bundle to create a window therefore
  fails to register, silently uses the class the first one registered, and gets **the first DLL's window
  procedure**; when that DLL is unloaded - which a host does routinely while scanning - the class is left
  pointing into unloaded code. docs/UI_DESIGN.md §10 specifies "one window class", which was written for
  one process with one copy of the code.

#### 2026-09-18 - the window-class collision, reproduced and fixed

`tools/vst3/editor_probe.cpp` (`keel-vst3-editor-probe`) loads built bundles as DLLs and drives the
host's editor sequence - LoadLibrary, InitDll, GetPluginFactory, createInstance, initialize,
createView, attached - keeping every bundle loaded and attached at once, as a host does.

Measured on the Guarded bundles of the two editor-bearing examples:

| Run | Before the fix | After |
|---|---|---|
| Reference Chain alone | attaches, 684x531, its own module owns the class | same |
| Poly Synth alone | attaches, 1592x1606, its own module owns the class | same |
| **Both in one process** | both attach, but **both windows run Reference Chain's window procedure**, and the process dies with `0xC000041D` (fatal exception in a window callback) at teardown | both attach; each window runs its own module's code, classes `KeelWindow.<module handle>`; no crash |
| **Both, then the first unloaded** | not reached: the crash above | the survivor keeps its own class and re-attaches |

The fix: the window class is registered against the module's own `hInstance` rather than the host
executable's, under a name carrying that module's handle, and `RegisterClassEx`'s result is checked
instead of discarded. `keel_vst3_editor_views` runs the two-bundle case in every leg.

That name was not the whole fix (2026-09-24): a base address can be reused after an unload. Windows does
not unregister a DLL's classes when it unloads it. With ASLR test DLLs registering the way Keel does and
loaded one after the other, a second DLL no larger than the first got the first's base in every run (80 of
80 for two DLLs laid out differently, in both orders and both ways of registering; 40 of 40 for the same
DLL loaded again) and found the first's class under its own name, while a larger one never did (0 of 40).
Where the two laid their code out differently, that class's procedure pointed into the second's unrelated
code, and a window made from it crashed on its first message (0xC0000005 or 0xC000041D). The probe, its
build lines and that output are in `docs/reviews/2026-09-24-window-class/`; the counts show that reuse
happens on this machine, not how often a host meets it. The class is now checked by
its window procedure at the module's first registration and replaced when it runs anything else
(`ui_window_class_registration_replaces_a_class_left_by_an_unloaded_module` tests the check). NOT
VERIFIED in a real host, which cannot be made to load a bundle at a freed base.

What this does **not** establish: that it was the cause of Live's refusal. It was not - see the next
entry, where Live's own log names a different cause. This remains a real defect found and fixed, and
the two-bundle case is on the checklist as steps 20 and 21; it has still not been run in Live, because
every Reference Chain Live created that day lacked a note port and was refused before any window existed.

#### 2026-09-18 - Live's own log names the refusal, and two re-runs had tested nothing

The owner re-ran Live against rebuilt bundles twice (14:09-14:15 and 15:04) and Reference Chain failed both
times with the same dialog. Rather than a third hypothesis, Live's own log was read
(`%APPDATA%\Ableton\Live 12.4.5\Preferences\Log.txt`). Every one of the six attempts since 00:08 ends the
same way:

```
info: VST3: plugin processor successfully loaded: Keel 'Keel Reference Chain' v1.0.0 (cid: {A4B3A8EE-3714-65BA-703C-A0DEA2D0CC62})
error: Vst3: plugin has instrument category, but no valid event input bus
error: VST3: No valid input bus could be found
error: VST3: Failed: Keel Reference Chain
```

The DLL loads and the processor is created; Live then refuses to make a device out of an instrument that
declares no event input. Reference Chain declared `Instrument|Synth` with no note port (it is driven by its
frequency parameter), while the poly synth beside it has one and was created every time. The VST3 SDK
validator passes such a plug-in, 47/47, because it does not know what a host makes of the category. The
window-class defect above was real, and was never what Live was objecting to.

Why the two re-runs established nothing: `C:\Program Files\Common Files\VST3` held **two copies of every
Keel plug-in** - the bare DLLs placed in a `Cardelli Plugins\` subfolder for the first run (created 00:03)
and the bundle folders installed at the top level for the re-run (13:33). Live's scanner registers both
(`%LOCALAPPDATA%\Ableton\Live Database\Live-plugins-1.db`, one `plugin_modules` row per file, fingerprint
`<size>:<mtime>` in hex; its own log is `PluginScanner.txt` beside `Log.txt`), the browser shows **one**
entry per class id, and `Log.txt` never says which file a device was created from. At 14:09 both copies
were the 07:18 build, without a note port; at 15:04 the top level held the rebuilt bundle with a note
port and the subfolder held the control without one. So neither re-run had demonstrably loaded a build with a
note port, and the control experiment - same tree, one line different - had been run on an unknown subject.
At 15:41, with the subfolder moved out and one copy of each plug-in left, Live created Reference Chain from
the note-port build (`VST3: Created: Keel Reference Chain`, preceded by `exposes no program change
parameters`, which is Live asking the event bus). It then played its 220 Hz sawtooth at 0 dB from the moment
it loaded, which is what a reference chain does and what no sheet had said.

Done in the framework the same day: `processor::isValid` refuses an instrument category with no input
note port, with Live's log line in its comment, so a product meets the rule in its own tests; the VST3
factory refuses a Spec that fails `isValid`, as the CLAP factory already did; the noise render model, an
instrument in name only, is now a generator; and Reference Chain declares a note port.

**Closed the same evening.** With one copy of each plug-in in the folder, Live created the note-port build at
15:41:25. With the control - the same tree, one line different, DLL hash `07D1DF0E…`, swapped into the same
path while Live was closed - Live refused it at 16:20:10 with the line above, word for word. Two builds that
differ in one line, created and refused in turn, each identified by its hash and by Live's own scanner: that
is the diagnosis confirmed, not inferred. Live's scanner recorded the swap too: the same path with fingerprint
`6aad8e78` (the 14:18 build) at 15:02 and `6aad9099` (the control) at 16:19. The landed build (`b8bf076`) is
staged in the owner's host-test folder to replace all four installed bundles for the rest of the checklist.

Still open from the same run: Poly Synth's meter, and its editor asking for **1592x1606** device
pixels - taller than a 1440p screen at 200 %, which a host has to refuse or scroll.

## Collect an automated run

From an installed-SDK product or the repository:

```
keel validate example.MyEffect --build-dir build --config Guarded --cycles 1000 --report evidence/run-001
```

Use the model name printed by `keel params list`. The report directory must be new; existing
reports are never overwritten. The default is three lifecycle cycles and a 120-second timeout per
step. Raise `--timeout` for longer campaigns. A timeout requests termination of the collector's
child process tree, including the native validator launched by its Python wrapper, and records a
failed step. If the operating system refuses cleanup, the report includes that error and warns that
children may remain; the collector still attempts to terminate and reap its direct child.

To exercise only the model, without the external validators:

```
keel validate example.MyEffect --build-dir build --config Guarded --cycles 100 --no-clap --no-vst3 --report evidence/model-001
```

That result is `partial`, with two explicit skips, and its `unverified` list names both format
validators. `pass`/`partial` exit zero; `fail`/`not-run` exit four. Report-directory/setup errors may
exit one before a report can be created. A successful command therefore does not imply full
coverage: consumers must inspect `status`, `counts`, `unverified` and the individual steps. The
legacy mode without `--report` retains its previous console-only validator handling; use report mode
for coverage accounting.

## Record contract

The installed schema is `share/keel/tools/keel/keelcli/validation-report.schema.json`; the source
copy is [validation-report.schema.json](../../tools/keel/keelcli/validation-report.schema.json). The
CLI tests check generated reports against it with the standard library alone, and check that the
checker refuses what the schema forbids. Each new directory contains `report.json` plus numbered
per-step logs.

| Field | Meaning |
|---|---|
| `scope`, `schemaVersion` | Automated validation only, record version 1 |
| `subject` | Registry name, bundle name, full exported product/parameter identity |
| `environment` | Observed OS version and machine, Python version and requested build configuration |
| `provenance.project` | Caller project's Git revision/dirty state, or null; never the SDK revision by inference |
| `provenance.sdkVersion` | Version reported by the compiled renderer; SDK source revision remains null when unknown |
| `provenance.artifacts` | Renderer, tested bundles and launchers, with per-file size and SHA-256; bundle resources included |
| `steps` | Discovery, simulated-host or format-validator; command, verdict, reason, elapsed time, exit code and log |
| `steps[].toolArtifact` | Exact selected external validator fingerprint; its version remains null when not reported in a structured form |
| `counts` | Passed/failed/skipped validation steps; discovery is excluded from counts but can fail the overall run |
| `unverified` | Always: real DAWs, editors, the format adapters' own lifecycle, hardware, released-product migrations. Also each format validator that did not run, and the runtime allocation guard when not compiled in |

The machine field describes the executing environment; it does not establish every architecture in
a bundle. Validator logs are authoritative for their versions and internal excluded tests. Hashes
identify the local artifacts but do not independently certify their source provenance.

## What the automated steps exercise

The simulated-host step runs the model compiled into `keel-render` - not the CLAP or VST3 binary -
through the layout/state/flush/reset simulations, a fixed and random block render comparison,
rejected-state preservation and repeated rate/capacity transitions. Each lifecycle cycle processes
zero, one and full-capacity blocks, resets, deactivates and reactivates the same instance. It is not
an editor, plug-in load/unload or host-automation test.

Processor tests separately preserve a fixed version-1 JSON contract fixture and verify rejection
of future schemas/missing migrations through JSON and binary state in preset, duplicate and project
contexts. A `Model::load` refusal after successful preflight leaves the parameters, and what the
audio thread hears, as they were (since 2026-09-24, for every context and for an undo step); what
the model itself changed before refusing still requires product-specific handling. ADR-0027 and its
amendment record both.

The external validators run in the SDK leg (`scripts/sdk_smoke.py`) on the scaffolded products'
Release bundles, and in `keel validate` where they are installed. On the development machine both
are installed under `%LOCALAPPDATA%\keel-tools`; the SDK leg's `results.json` and step logs are the
record of each run.

## Remaining acceptance work

- **For a returning EARTHQUAKE session**: the UnReal Reverb session cold-read `docs/earthquake-host-checks.md`
  (at `d5cb3d7`) and filed six findings as `docs/reviews/2026-09-18-earthquake-host-checks.md` on branch
  `work/unreal`. It is deliberately not on `main`, because merging that branch would drag
  EXP-U011 along with it, and EARTHQUAKE's chat was closed and could not act on it. Read it without checking
  anything out: `git show work/unreal:docs/reviews/2026-09-18-earthquake-host-checks.md`. All six are about pass
  conditions in that product's sheet, none about a framework path. Landing it is EARTHQUAKE's call, not this
  session's.
- Finish the [Ableton Live 12 checklist](ableton-live-12-windows.md) step by step and record it above:
  the 2026-09-17 run reported four plug-ins' load behaviour, not the 19 numbered steps. Then a second
  Windows host, which must load CLAP (Live does not).
- **Editor views are now opened by `keel_vst3_editor_views`** in every leg, for the two example
  bundles with editors. Since 2026-09-24 it also requires each bundle's module to be gone from the
  process after the last release, `ExitDll` and `FreeLibrary`, so no thread the C runtime started in
  the bundle (a Keel thread among them) survives `ExitDll` and `FreeLibrary`. That is less than "no
  thread outlives the last instance": a thread joined only in `ExitDll` passes, because the probe calls
  `ExitDll` as a well-behaved host does, and would leak in a host that never calls it (ADR-0050's
  evidence on unloading). A `CreateThread` thread or a COM object left behind does not pin the module
  and is not caught either. Today's example bundles start no thread, so it is a regression guard.
  Still uncovered: CLAP editors, a product's own bundles, resizing through
  `onSize`/`checkSizeConstraint` against a real frame, and an editor larger than the screen.
- Archive state/project fixtures from identified released product binaries, including migrations.
- Add adapter-specific automation/transport, 64-bit-buffer, editor and load/unload scenarios to the collector.
- Capture tool versions in a structured form when a validator supports it; retain raw banners otherwise.
- Run native platform/device acceptance on available systems; iterative Mac testing remains deferred.
