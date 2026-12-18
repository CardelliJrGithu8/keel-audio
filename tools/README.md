# Tools

## keel (tools/keel)

The command line over every tool below and the build tree (docs/TOOLING.md, ADR-0021): `bin/keel` or `bin\keel.cmd` with the commands `new`, `validate`, `render`, `profile`, `trace`, `params`, `bench`, `package`, `embed` and `docs`; Python 3.11+, standard library only. Its unit tests run under ctest as `keel_cli_tests`.

## keel-render

Renders a registered model from a scenario file through the offline host (`keel::render`):

```
keel-render --scenario s.json --out render.wav [--measure] [--no-rtcheck] [--start <frames>]
            [--in-place] [--zero-length-every <n>] [--load-state <file>] [--save-state <file>]
keel-render --list
keel-render --validate <model> [--cycles <n>] [--no-notes]
keel-render --params <model> [--json | --md | --schema]
keel-render --scenario s.json --out r.wav --stats-json stats.json --trace 64
```

Exit codes: 0 ok, 1 usage, 2 scenario or input error, 3 render error, 4 realtime violations, 5 non-finite output.
`--params` prints a model's parameter table (text, `--json`, `--md`) or, with `--schema`, the JSON Schema of its instance state; `--stats-json` writes the render statistics for `keel profile`; `--trace [<n>]` keeps the realtime guard's violation reports with their frames and prints them symbolised after the render (docs/TOOLING.md).
The scenario format is documented in `keel/render/include/keel/render/scenario.hpp`. Build with any preset; the
Guarded configuration counts allocations inside `process()` as violations.

Registered models: the built-ins `keel.Gain`, `keel.Noise` and `keel.Echo` (`keel/render/src/registry.cpp`), the
M3 reference chain `keel.ReferenceChain` (`examples/reference_chain`, six parameters `chain.*`) and the M9 poly
synth `keel.PolySynth` (`examples/poly_synth`, twelve parameters `synth.*`; notes come from the scenario's events),
and the M12 spectral freeze `keel.SpectralFreeze` (`examples/spectral_freeze`, four parameters `freeze.*`, an effect with
latency 2047 that needs an input file) and granular sketch `keel.GranularSketch` (`examples/granular_sketch`, thirteen
parameters `sketch.*`, an effect granulating its input file), and every product under `products/` registered with `keel_register_render_model()` (docs/TOOLING.md).
Example:

```
keel-render --scenario examples/reference_chain/scenarios/sweep.json --out sweep.wav --measure
```

renders a four-second sweep under a random block plan and reports 0 realtime violations in Guarded builds.

`--validate` is the Keel validator host (ROADMAP M5): it drives the model through
`render::simulateAll` (layout negotiation, state round trips in every context, flush while inactive,
reset storms), renders one second of noise under a fixed and a random block plan inside the realtime
guard, and compares the two renders bit for bit. Exit 0 on a clean pass, 2 for an unknown model, 4 when
any check fails. Run it in the Guarded configuration so allocations inside `process()` count.

A model with a note input is played four overlapping notes during that second, and the output says so
(`notes: 4 played and released`). Until 2026-11-13 none was played: an instrument rendered silence under
both plans and the comparison passed on nothing (found by the Chaos Engine session). When both renders
are silent all the same - `--no-notes` makes an instrument so - the line reads `block-partition
independence: NOT CHECKED` and the last line counts it: `PASS: 0 failure(s), 1 check(s) not made`. The
exit code stays 0: a silent model is not a broken one, but nothing was shown about its blocks.

## scripts/validate_clap.py

Runs free-audio's `clap-validator` on a `.clap` bundle when the executable is installed
(`KEEL_CLAP_VALIDATOR`, `--validator <path>`, the PATH, or `%LOCALAPPDATA%\keel-tools\clap-validator\`,
where version 0.4.1 is installed on the development machine); the validator itself is a tool and is
not vendored.
See docs/PLUGIN_FORMATS.md section 3 for the three validation layers.

## scripts/validate_vst3.py

Runs the VST3 SDK's validator on a bundle: `python scripts/validate_vst3.py "<build>/plugins/Release/Keel Reference Chain.vst3"`.
The validator is not vendored: the script uses `KEEL_VST3_VALIDATOR`, then `--validator <path>`,
then a `validator` on the PATH, then the tool build under `%LOCALAPPDATA%\keel-tools\vst3sdk\build`
(built from the SDK superproject with its `base`, `pluginterfaces`, `public.sdk` and `cmake`
submodules at the vendored tag: `cmake -S <sdk> -B <sdk>/build -DSMTG_ENABLE_VST3_PLUGIN_EXAMPLES=OFF
-DSMTG_ENABLE_VSTGUI_SUPPORT=OFF` and `cmake --build <sdk>/build --target validator`). Result for
the reference chain with the 3.8.1 validator: 47 passed, 0 failed (docs/PLUGIN_FORMATS.md §5).

## keel-ui-demo (examples/ui_demo)

Opens the reference chain's editor in a standalone window (the chain runs offline on a timer so
the output meter moves), or renders it once to a PNG:

```
keel-ui-demo --screenshot editor.png 2
```

The PNG path is the check that the UI looks right without a host; the window is the check that
input, DPI and frame pacing work on a real display. Built when `KEEL_BUILD_UI` is on.

## keel-poly-synth (app)

The M9 poly synth (docs/MODULATION.md §5) on the same shell, with its editor and factory presets since M16
(knobs per parameter group, the preset bar, the output meter; `--headless` for none):
`<build>/apps/<config>/keel-poly-synth.exe`. `keel-poly-synth --midi-in "Keyboard" --headless --seconds 60`
plays a MIDI keyboard; `--param synth.unison=3 --param synth.cutoff=1200` sets parameters; `--workers 3`
starts three realtime worker threads for the synth's voice chunks (docs/MULTICORE.md; the banner says
whether they got realtime scheduling); sessions, devices and exit codes are as below. `--profile` (every app) shows the block-time feed in the window title and prints a `profile:` line per second when headless (docs/TOOLING.md).

## keel-reference-chain (app)

The reference chain as a standalone application on the app shell (docs/DEVICES.md §7), built
by `keel_add_standalone_app` into `<build>/apps/<config>/keel-reference-chain.exe`.

```bash
keel-reference-chain --list-devices
keel-reference-chain                                   # the editor window on the default output
keel-reference-chain --headless --seconds 10 --param chain.gain=-12
keel-reference-chain --preset sounds/Bright.keelpreset   # a preset file (docs/PRESETS.md), before --param
keel-poly-synth --preset Pad                           # or one of the product's factory presets by name
keel-reference-chain --output "Speakers" --rate 44100 --buffer 128 --input "Microphone" --midi-in "Keyboard" --session song.json
keel-reference-chain --config studio.json              # read the file; flags after it override; written when new
keel-reference-chain --exclusive                       # WASAPI exclusive mode (other applications are cut off)
```

Device arguments take an id from `--list-devices` or a case-insensitive fragment of a name. The
program prints the stream it got (device, mode, rate, period, channels, latency), then a summary
at exit (callbacks, overruns, worst callback time, dropped input frames, capture packets the engine
flagged as discontinuous (docs/DEVICES.md §3) and MIDI, and
`worst start gap X ms (period Y ms)`: the longest interval between two callbacks' starts, a raw
maximum of scheduling plus the previous callback and its device I/O, not a glitch count; see
docs/DEVICES.md §2). The period printed there is the stream's block length. On the converted shared
path the engine wakes at its own default period, about 10 ms here, so a normal gap is about that
and can be several times the printed period (128 frames at 44.1 kHz prints 2.902 ms). Exit codes:
0, 1 usage, 2 a device or configuration error, 3 the stream could not be opened. Ctrl+C stops
and still saves the session.

