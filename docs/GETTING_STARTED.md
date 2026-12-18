# Build your first KEEL effect and instrument on Windows

This walkthrough uses the installed SDK and the files produced by `keel new`; no edits to KEEL's
source are needed. The same generated models, editors, tests and preview scripts are built and
exercised by `scripts/sdk_smoke.py`, the SDK leg the framework runs before every change lands.

## Prepare the SDK and tools

Open an x64 developer PowerShell for the MSVC tools (for example `Launch-VsDevShell.ps1 -Arch amd64
-HostArch amd64`), with CMake 3.28 or later, Ninja and Python 3.11 or later on PATH. Install both
Guarded and Release configurations of the same KEEL SDK with UI enabled. Framework maintainers can
build that SDK using docs/SDK.md section 1.

Set these paths to your installation and a directory for your own products:

```powershell
$sdk = 'C:\Keel SDK'
$keel = Join-Path $sdk 'share/keel/tools/keel/keel.py'
$products = Join-Path $env:USERPROFILE 'Keel Products'
python $keel --version   # the command line's own version, not the SDK's
```

This guide is also installed at `share/keel/docs/GETTING_STARTED.md`.

## Build an effect

```powershell
python $keel new FirstEffect --kind effect --editor --external --vendor 'My Studio' --dir $products
$effect = Join-Path $products 'first_effect'
cmake -S $effect -B "$effect/build" -G 'Ninja Multi-Config' "-DCMAKE_PREFIX_PATH=$sdk" -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
cmake --build "$effect/build" --config Guarded
ctest --test-dir "$effect/build" -C Guarded --output-on-failure
python "$effect/preview.py" --keel $keel --build-dir "$effect/build" --out "$effect/build/preview/first"
```

Name the compiler when you configure: with LLVM on PATH CMake can otherwise choose `clang++`, and
the SDK's package checks that a product uses the toolchain the SDK was built with.

The effect is a gain followed by a low-pass filter. Its render contains deterministic noise with
gain and tone automation. Open `build/preview/first/preview.wav` in an audio player. The workflow
runs offline; it does not open a device, install a plug-in or launch a DAW.

The generated directory is a complete product project:

| File | What to change |
|---|---|
| `include/first_effect/first_effect.hpp` | Stable parameter IDs and the model's public declarations |
| `src/first_effect.cpp` | Parameter descriptors, product identity, configuration and processing |
| `src/first_effect_editor.cpp` | The editor layout; its visible parameter knobs use the parameter table and binder |
| `presets/Init.keelpreset`, `presets/Warm.keelpreset` | Factory values and preset metadata |
| `scenarios/preview.json` | The input routing, block sequence and automation used by the preview |
| `tests/first_effect_test.cpp` | Registry/spec checks, audible gain behavior, block-partition equivalence and factory preset loading |
| `CMakeLists.txt` | Model/editor libraries, tests, renderer, CLAP, VST3 and standalone targets |

## Understand the parameter and state path

The effect's IDs are `first_effect.gain` and `first_effect.tone`. The preview exports their actual
descriptors to `parameters.json`: IDs, ranges, units, defaults and flags. Automation points in
`scenarios/preview.json` use seconds and plain values: `-6.0` means -6 dB for gain, and `2000.0`
means 2 kHz for tone. They are applied on the model's declared control grid; they are not normalized
values or a promise that every parameter changes on every sample.

The preview loads the Init preset before activation. Automation then changes selected values during
the render. The resulting `state.json` uses the same instance-state envelope accepted by the
plug-in/app, while `.keelpreset` adds preset metadata around that state. The renderer accepts both
envelopes in JSON or binary form. Its `--save-state` output remains bare instance state, not a new
named preset. Preserve IDs and schema versions when changing a product: renaming an identifier can
break saved automation and projects even when its display label looks unchanged.

Try `--preset "$effect/presets/Warm.keelpreset"` with a new `--out` directory. Remove the scenario's
automation lanes when comparing the preset's untouched values. To add a parameter, add its stable
ID and descriptor, consume it in processing, update presets as needed, and extend the behavior test.
The generated editor builds a bound knob for each visible descriptor and reflows when its window is
resized (`ui::Resizing::Reflow`; set `Resizing::Zoom` for an editor that is magnified as a whole,
docs/UI_DESIGN.md §12). Keep allocation and setup in
the control/configuration path; the generated tests check realtime safety and partition independence.

Each run keeps `scenario.json`, `parameters.json`, `state.json`, `stats.json`, `preview.wav` and
`validation/report.json`. Effect runs also keep their generated input and input scenario; render the
scenario through `preview.py`, which writes that input beside it. A reused output directory is
rejected so an earlier result is preserved. The report is `partial`, with two explicit
format-validator skips. Inspect its `unverified` list: a successful preview is not DAW, editor or
plug-in adapter certification. A Release report also records that its allocation guard was not
compiled in.

## Build an instrument

```powershell
python $keel new FirstSynth --kind instrument --editor --external --vendor 'My Studio' --dir $products
$synth = Join-Path $products 'first_synth'
cmake -S $synth -B "$synth/build" -G 'Ninja Multi-Config' "-DCMAKE_PREFIX_PATH=$sdk" -DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl
cmake --build "$synth/build" --config Guarded
ctest --test-dir "$synth/build" -C Guarded --output-on-failure
python "$synth/preview.py" --keel $keel --build-dir "$synth/build" --out "$synth/build/preview/first"
```

This scaffold has eight oscillator voices, attack/release envelopes, level control and modulation.
Its scenario supplies note-on/off events and level automation; no input WAV is required. The test
checks silence before notes, sound while held, release behavior and block-partition equivalence.
Its second factory preset is `Pad.keelpreset`. Generated editor code is compiled into the products;
interactive editor behavior still needs inspection in the standalone app and chosen DAWs.

## Test and package Release

For the effect (use `$synth` for the instrument):

```powershell
cmake --build "$effect/build" --config Release
ctest --test-dir "$effect/build" -C Release --output-on-failure
python "$effect/preview.py" --keel $keel --build-dir "$effect/build" --config Release --out "$effect/build/preview/release" --package
```

The package contains the CLAP bundle, VST3 bundle including `moduleinfo.json`, standalone executable
and a hash manifest. The name/version are read from the built model. This is a local archive; it is
not signed or published. Use the generated README's target table to locate the binaries.

To build the Windows Setup program as well - it installs the plug-ins where hosts look, adds the app to
the Start menu and uninstalls cleanly ([INSTALLER.md](INSTALLER.md)):

```powershell
python $keel package "First Effect" --app first-effect --installer --build-dir "$effect/build" --config Release --out "$effect/build/dist"
```

It is unsigned unless you pass a certificate (`--thumbprint` and `--timestamp-url` for a release). Running
it with `/quiet /root=<an empty folder>` installs into that folder only, without touching the computer.

To run the external format validators (the VST3 SDK validator and clap-validator, found as
`scripts/validate_*.py` describe) and keep the result as evidence, name the model the way
`python $keel params list --build-dir "$effect/build"` prints it:

```powershell
python $keel validate my-studio.FirstEffect --build-dir "$effect/build" --config Release --report "$effect/build/evidence/release-1"
```

## When a step fails

| Symptom | Remedy |
|---|---|
| `--keel` does not name a file | Point it at the installed SDK's `share/keel/tools/keel/keel.py` |
| `find_package(Keel)` cannot find a compatible version | Check `CMAKE_PREFIX_PATH`; use the SDK minor version requested by the generated CMake project, then reconfigure in a new build directory |
| CMake chose `clang++`, or the package reports an architecture or compiler mismatch | Open an x64 developer shell and configure a new build directory with `-DCMAKE_C_COMPILER=cl -DCMAKE_CXX_COMPILER=cl` |
| No `keel-render` | Build the product with tools enabled and pass its build directory and configuration |
| Unsupported configuration or missing imported library | Install and build matching Guarded or Release configurations; the default SDK does not provide Debug |
| Existing preview directory | Choose a new `--out`; failed runs retain their partial artifacts |
| No sound | Check the scenario: effects need input, instruments need notes; inspect `stats.json` and parameter ranges |
| Release package missing a required target | Build all product targets, including both formats and the standalone app |

## What this walkthrough does not establish

The SDK leg reopens saved state in fresh renderer processes with automation removed, compares the
saved parameter values and the repeated output bytes. That is a same-SDK reopening test: it does not
establish upgrades between released SDK or product versions, and it does not show that every
restored value reaches the product's processing. No DAW has loaded these products as part of it;
real-host acceptance is a separate, recorded step, starting with the host checklists in the
framework's `docs/hosts/`.
