# Real-host acceptance: Ableton Live 12 on Windows (VST3)

An agent runs this, once one has been shown able to drive Live on this machine; it is never handed to the owner,
whose standing rule since 2026-09-20 is that verification is the agents' job (the root `CLAUDE.md`). No agent has
yet been shown able to: the session is usually locked and the display runs at 200 %, and what exists is a
window-capture helper for Keel's own standalone app, not host automation. Until then a step reads Not run unless a
result below says otherwise. It is the first real-DAW row of the host ledger
([README.md](README.md)). Validators and Keel's simulated host do not fill this row: only these
steps, run in Live, do. Live does not load CLAP, so CLAP acceptance needs a second host.

Status: written 2026-09-13; resize steps added 2026-09-14 (M64); the prepared host-test folder and the sidechain
steps added 2026-09-16 (ADR-0049); steps 20-21, the install location and "Live's own records" added 2026-09-18 after
the first run and two re-runs ([README.md](README.md)); Live's custom folder added to steps 2 and 3 on 2026-09-23; who runs it, and rows N1-N3, T1 and S1e, on 2026-09-27
(asked by Velocity Magnet).
Step 1 has been run; the numbered steps have not.

## Before you start

1. Get the Release bundles of the revision under test, and note the revision. The framework session prepares
   them for a run under `Desktop\Claude Projects\Keel\Keel host tests\<date> <revision>\`: `VST3\` and `CLAP\`
   folders, a copy of this checklist, and a short run sheet. To build them yourself instead, note the revision with
   `git rev-parse --short HEAD`.
2. Install the bundle folders (the whole `.vst3` folder, not the DLL inside it) into the system folder
   `C:\Program Files\Common Files\VST3\`, which needs administrator rights; the framework session does it through
   the elevation prompt when asked. **Keep one copy of each plug-in anywhere Live scans.** Live's browser shows one
   entry per plug-in identity however many files carry it, and its log does not say which file a device was created
   from: on 2026-09-18 a `Cardelli Plugins\` subfolder of older bare DLLs stood in for two re-runs of a rebuilt
   bundle, and neither re-run tested anything. Before a run, look in the folder for a second copy. The build tools
   write bundles to `%LOCALAPPDATA%\keel-build\win-msvc\plugins\Release\`, but when the build ran inside the Claude
   desktop app, Windows keeps that folder in the app's private storage, so File Explorer and Live find it at
   `%LOCALAPPDATA%\Packages\Claude_pzs8sxrjxfjjc\LocalCache\Local\keel-build\win-msvc\plugins\Release\`.
   A product built against the SDK has its bundles under `<product>\build\plugins\Release\` and
   follows the same steps - **except that Live already has a copy of every product.** Since 2026-09-23 a scheduled
   task copies the newest build in each `Desktop\Claude Projects\<Product>\Builds\` into
   `Desktop\Claude Projects\VST3 Plugins\Latest\`, which Live scans as its custom folder (step 3), keyed by the class
   id. A product bundle installed into the system folder for a run is therefore a second copy of that product, the
   case this step warns about. Test a product from `Latest\` instead. To test one particular build, make the sync
   choose it: put it under the product's `Builds\` so it is the newest there, or rename any newer build folder to
   include "do not install", and within a minute `Latest\` holds exactly that build. **Do not take a copy out of
   `Latest\` for a run** - the task runs every minute and puts the newest build back partway through. The
   four Keel examples are not affected - they never go through a `Builds\` folder, so they are only in the system
   folder. How the sync works: `Desktop\Claude Projects\VST3 Plugins\START HERE.md`.
   - `Keel Poly Synth.vst3` (instrument; its editor reflows when resized)
   - `Keel Reference Chain.vst3` (instrument; its editor zooms when resized)
   - `Keel Spectral Freeze.vst3` (effect; reports 2 047 samples of latency)
   - `Keel Granular Sketch.vst3` (effect)
3. Restart Live, or Settings (Preferences in older versions) > Plug-Ins > Rescan. Live scans the system folder
   whether or not a custom folder is set, and on this machine one is: Live 12.4.5's scan at 16:06 on 2026-09-23
   logged `C:\Program Files\Common Files\VST3` as "(global)" and `...\VST3 Plugins\Latest` as "(custom)" in
   `PluginScanner.txt` (see "Live's own records" below). Both are "anywhere Live scans" for step 2.
4. Record: Live version (Help > About Live), Windows version, audio driver type and device, sample
   rate and buffer size.

## Steps

Mark each Pass, Fail or Not run, with a note.

| # | Step | Pass when |
|---|---|---|
| 1 | Find the four plug-ins in the browser under Plug-Ins > VST3 and load each on a new track | Each loads without an error dialog; names and instrument/effect placement are right |
| 2 | Poly Synth on a MIDI track: play notes (computer keyboard or controller) at buffer 128, then 512 | Sound, no crackles or stuck notes |
| 3 | Open and close each editor window ten times; move every control | Controls respond and the sound follows; no crash, no blank window |
| 4 | Change Windows display scaling to 150% (or move the window to a screen with a different scale) and reopen the editor | The editor is sharp and not cut off |
| 5 | Drag the corner of the Poly Synth editor's window: larger, then smaller than it opened | The layout spreads into the room while dragging, without flicker or black areas; it stops at its opening size rather than cutting off controls |
| 6 | Drag the corner of the Reference Chain editor's window, then move that window to a screen with a different scale | The editor grows and shrinks as a whole, in proportion, between three quarters and twice its size; after the move it keeps its size on screen |
| 7 | Resize both editors, save the Set, quit Live, reopen the Set and open both editors | Each editor opens at the size it was left at |
| 8 | Draw automation for one Poly Synth parameter in Arrangement view and play it | The sound and the editor's control follow the lane |
| 9 | Arm automation recording and move a control in the editor | Live writes the movement as one automation gesture |
| 10 | Press Ctrl+Z in Live after a control change | Live's undo reverts the change; nothing crashes |
| 11 | Set distinctive values on all four plug-ins, save the Set, quit Live, reopen the Set | Every value, and the sound, come back exactly |
| 12 | Duplicate a track that holds a plug-in (Ctrl+D) | The copy sounds and shows the same settings |
| 13 | Save a Live device preset from the device title bar, change settings, load the preset | The settings come back, and the editor keeps its current size |
| 14 | In a plug-in editor: load a factory preset, save a user preset, reload it | Presets load and save |
| 15 | Latency: put one audio clip on two tracks; add Spectral Freeze at its defaults (Freeze off, Mix 1, Shift 0 st, Gain 0 dB, which pass audio unchanged 2 047 samples late) on one, and a Utility with phase invert on the other; play both | Near silence: Live compensates the reported latency (Options > Delay Compensation on) |
| 16 | Export 30 s containing the synth and an effect (File > Export Audio/Video), and Freeze one track | The export sounds the same as realtime playback; no gaps or glitches |
| 17 | While the Set plays, change the sample rate 44.1 > 48 > 96 kHz and the buffer 128 > 512 > 2048 | Audio returns after each change; no crash |
| 18 | Load 16 Poly Synth instances playing chords; watch Live's CPU meter; delete devices while playing | No dropouts beyond what the CPU meter explains; no crash |
| 19 | Quit Live with plug-in editors open | Live exits normally |
| 20 | **Several different Keel plug-ins at once**: load two or more *different* Keel plug-ins that have editors - an example beside a product, not two copies of one - and open every editor together | Every editor opens and draws. Each Keel plug-in in a host's process must own its own window class; before 2026-09-18 they shared one, and the second plug-in's editor ran the first's code (docs/hosts/README.md) |
| 21 | With those editors open, **delete one plug-in's device**, then open and close the others' editors several times | No crash, and the remaining editors still work. This is the case that killed the process before the fix: a host unloading a bundle whose code the other plug-ins' windows were running |

## Sidechain (once a plug-in declares one; ADR-0049)

The framework side landed on 2026-09-17 (ADR-0049 accepted and built: silence at the configured width, the VST3
`kAux` bus and CLAP port activation, the offline renderer's `inputs.sidechain`), but no plug-in the owner can load
declared a sidechain then - the probe that exercises the contract is a test model, not a product. COLLISION's
plug-in has declared one since `988776a5` (2026-09-17): an audio effect with an optional `Sidechain` input bus,
"kick". So S1e and S2 need no new build; S3 needs a plug-in that reports nonzero latency, and COLLISION reports
0. Velocity Magnet asked for S1e on 2026-09-27: whether Live offers an effect a sidechain source at all decides
their reference-capture design.

| # | Step | Pass when |
|---|---|---|
| S1 | Load a Keel instrument whose only audio input is a sidechain | Live lists it among instruments and offers a sidechain source in its device |
| S2 | While the transport runs, choose a sidechain source, then clear it | Record when the plug-in starts and stops reacting to the source (at once, or only after playback restarts). Reacting only after a restart is recorded as a finding against ADR-0049 rule 1 |
| S1e | Load COLLISION's VST3 (an effect with an optional sidechain) on an audio track | Live offers a sidechain source in its device; record where, and whether choosing one activates the bus without a restart |
| S3 | Alignment, measured: put an impulse on the plug-in's main input and one on its sidechain at the same timeline position, with the plug-in reporting nonzero latency, and render | The two impulses come out at the same sample offset; record the offset in samples. A nonzero offset means the host does not compensate the sidechain path |

## Note input on an effect, and the transport under latency compensation (asked by Velocity Magnet, 2026-09-27)

Whether Live gives an effect notes at all decides whether an effect product may take MIDI (their OD-6), and which
instant a block's quarter-note position describes when Live compensates a plug-in's latency decides how a
tempo-locked effect places itself (their K-2; `keel/events/transport.hpp` says NOT VERIFIED until this runs). Both
need a Keel probe effect that declares an event input bus, reports a nonzero latency and logs what it receives per
block. That probe is NOT BUILT as a loadable bundle yet.

| # | Step | Pass when |
|---|---|---|
| N1 | The probe effect on an audio track, with a MIDI track's output routed to it | Note on and note off reach it at the frames Live's clip places them |
| N2 | CC64 (sustain) from that MIDI track | It reaches the plug-in through `IMidiMapping` as the sustain controller |
| N3 | Pitch bend, including a bend held before a note starts | The bend reaches it, and a note started under the held bend starts bent (`22dbb83` made the adapter keep that rule; this observes it in a host) |
| T1 | Export while the probe reports a nonzero latency and logs `ppqPosition`, `samplePosition` and `hasMusicalPosition` per block | Record, in samples and with its sign, the offset between the logged position and the timeline position of the audio the block carries; it goes into transport.hpp with Live's version |

## When something fails

Save the Set that shows it (`.als`), write the steps from a fresh Live start, note the time, and
keep any crash dialog's text. Then read Live's own records below before forming a hypothesis: on
2026-09-18 two hypotheses formed from the plug-in's side each cost the owner a restart, and the log
had named the cause since the first attempt. Each reproducible failure becomes a regression test
before the row is marked Pass.

## Live's own records

All under `%APPDATA%\Ableton\Live <version>\Preferences\` unless said otherwise; Live writes them as it runs and
they survive its exit.

| File | What it holds |
|---|---|
| `Log.txt` | Everything Live did, timestamped to the microsecond. A VST3 device's creation is the run `VST3: Going to create: <name>`, `VST3: plugin processor successfully loaded: <vendor> '<name>' v<version> (cid: {...})`, then either `VST3: Created: <name>` or `error:` lines naming the reason followed by `VST3: Failed: <name>`. It never names the file the device came from. `PluginManager: Scan start` / `Plugins: scanner process stopped` bracket each scan |
| `PluginScanner.txt` | The scanner process's own log: `VST3: check plugin at path: "<file>"`, `plugin already scanned. Rescan` when the fingerprint changed, `found: <name>` with vendor, class id and `fp: <size>:<mtime>` in hex. This is the record of *which files* Live knows and when it last read them |
| `%LOCALAPPDATA%\Ableton\Live Database\Live-plugins-1.db` | SQLite: `plugin_modules` (one row per scanned file: path, fingerprint, scan state) and `plugins` (one row per class per module: `device:vst3:instr:<cid>` or `device:vst3:audiofx:<cid>`, name, vendor, version, sub-categories). Two rows with one class id mean two copies of a plug-in, and the browser will show one entry. Read it with Python's `sqlite3` while Live is closed |
| `Crash\` | Crash reports, if Live itself went down |

## Results

Not run, and not given to the owner: N1-N3, T1 and S1e (added 2026-09-27), because no agent has been shown able to
drive Live 12 on this machine. Each gets a line below the day one does.

| Date | Revision | Live version | Driver, rate, buffer | Result | Notes |
|---|---|---|---|---|---|
| 2026-09-17 | `dd093f4` | 12.4.5 | not recorded | step 1: Reference Chain refused; nothing else run | Live's log: "plugin has instrument category, but no valid event input bus" ([README.md](README.md)) |
| 2026-09-18 | `d1817b0` and a 14:18 rebuild | 12.4.5 | not recorded | step 1 again: refused, same line, twice; then, with one copy left, **created** at 15:41; the control without the note port **refused** at 16:20 | The folder held two copies of each plug-in; which one Live created is unknown, so neither re-run tested the rebuild. With the subfolder gone, the note-port build was created and the one-line control was refused: diagnosis confirmed ([README.md](README.md)). The chain plays its 220 Hz sawtooth at 0 dB from the moment it loads, which no sheet had said |
