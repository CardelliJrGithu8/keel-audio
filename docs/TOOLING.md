# Keel — Tooling

The `keel` command line (ROADMAP M15, ADR-0021) is the product developer's front door to the
framework's tools: scaffolding, validation, rendering, profiling, realtime tracing, parameter
export, benchmarks, packaging, resource embedding and the documentation site. It is a small
Python program (`tools/keel/`, standard library only, Python 3.11+) that drives the built C++
tools; everything that measures or checks audio runs in C++ (`keel-render`, the test and
benchmark executables). Nothing here is a runtime dependency of a product.

```
bin/keel <command> [options]        POSIX shells (also Git Bash on Windows)
bin\keel.cmd <command> [options]    cmd.exe and PowerShell
python tools/keel/keel.py ...       any Python 3.11+
```

Every command that uses a built tool takes `--build-dir <tree>` (default `$KEEL_BUILD_DIR`, else
`%LOCALAPPDATA%\keel-build\win-msvc`) and `--config <Guarded|Release>` (default `$KEEL_CONFIG`,
else the command's own default: Guarded for the checks, Release for the measurements). Build the
targets a command needs first (`cmake --build --preset win-msvc-guarded --target keel_render_tool`
covers most of them); a missing tool is reported with the target to build. Exit codes: 0 success,
1 a usage or environment error (printed as `keel <command>: ...`), the command's own codes below.

## Commands

| Command | What it does | Default config |
|---|---|---|
| `keel new <Name> [--kind effect\|instrument] [--editor] [--vendor v] [--id rdns]` | scaffolds `products/<snake_name>/` from `tools/keel/templates` | – |
| `keel validate <model> [--name <bundle>] [--no-clap] [--no-vst3] [--no-render]` | the Keel validator host, clap-validator and the VST3 validator on the product's bundles; exit 4 on any failure | Guarded |
| `keel render <scenario.json> -o <out.wav> [-- keel-render options]` | the offline host (docs/TESTING.md, `keel/render`) | Release |
| `keel profile <model> [--seconds 2] [--block 512] [--random-blocks] [--kind ...] [--scenario f] [--json f]` | block-time report of a generated (or given) scenario against the block budget | Release |
| `keel trace <model> [--limit 64] [--seconds 1] [--scenario f]` | realtime violations with symbolised call stacks; exit 5 when any occurred | Guarded |
| `keel params export <model> [--format text\|json\|md\|schema] [--out f]`, `keel params list` | parameter tables, the JSON Schema of the instance state, the registered models | Release |
| `keel bench [--filter s] [--only exe] [--out dir] [--compare] [--merge] [--baseline f] [--min-seconds s]` | runs every `*_bench` executable (a product's is named by its own target) with `--json`; compares with and merges into the baseline the run's compiler selects (docs/BENCHMARKS.md) | Release |
| `keel fuzz [--target s] [--seconds n] [--out dir] [--build-dir tree]` | runs the libFuzzer targets of a `win-clangcl-fuzz` build over their seed corpora with the sanitizer runtime on PATH; keeps artifacts, fails on a finding (docs/TESTING.md) | Guarded, the fuzz tree |
| `keel package <bundle name> [--app exe] [--version v] [--out dir] [--readme f] [--installer [--model m] [--license f]] [signing options]` | zips the `.clap`, `.vst3` and standalone app with a `manifest.json` (sizes, SHA-256); `--installer` also builds the Windows Setup program, and a certificate signs every binary first (docs/INSTALLER.md) | Release |
| `keel sign <files or bundles> (--pfx f \| --thumbprint t \| --dlib d --dlib-metadata m) [--timestamp-url u]`, `keel sign --verify <files>` | Authenticode-signs Windows binaries with signtool, then has Windows verify each one; `--verify` only verifies | – |
| `keel embed <table> [files...] [--files-from list] --out dir [--root dir] [--namespace ns]` | generates a resource table (`<table>.hpp/.cpp`) from files named as arguments or in a list | – |
| `keel docs [--out dir] [--open]` | renders the Markdown documentation to a static site (default `build/docs-site`) | – |

Model names are the render registry's (`keel params list`): the built-ins `keel.Gain`, `keel.Noise`,
`keel.Echo`, the examples `keel.ReferenceChain`, `keel.PolySynth`, `keel.SpectralFreeze`,
`keel.GranularSketch`, and every product registered with `keel_register_render_model()` (below).

## Products

The installed-SDK walkthrough is [GETTING_STARTED.md](GETTING_STARTED.md). New products include
`preview.py` and `scenarios/preview.json` for an audible render with automation, a factory preset,
saved state, statistics and validation evidence. The generated README documents the script and
optional Release packaging. `keel render -- ... --load-state` accepts `.keelpreset` envelopes as
well as bare instance state, in JSON or binary form; saved output remains bare instance state.

`keel new TapeDelay --kind effect` creates `products/tape_delay/` with the model
(`include/tape_delay/tape_delay.hpp`, `src/tape_delay.cpp`), a conformance test, a benchmark, a
README and a `CMakeLists.txt` that declares the library, `keel_add_test`, `keel_add_bench`,
`keel_add_clap_plugin`, `keel_add_vst3_plugin` and `keel_add_standalone_app` targets, exactly as
the examples do. `--kind instrument` scaffolds an eight-voice oscillator synth with a note port
instead of a low-pass-and-gain effect; `--editor` adds a `ui::Editor` (one knob per parameter, a
bypass toggle, an output meter; it reflows when its window is resized) and the UI targets behind
`KEEL_BUILD_UI`. The root
`CMakeLists.txt` globs `products/*/CMakeLists.txt` (`CONFIGURE_DEPENDS`), so a new product only
needs a re-configure.

The templates carry the framework's rules: a `processor::Model` with a static parameter table
and spec, control-rate parameters read on the absolute control grid (docs/REALTIME_SAFETY.md
RS-12b), per-sample lanes for smoothed gains, note events applied at their segment, meters
published through the feeds, and a test that renders under five block plans and in realtime mode
and requires bit-identical output plus zero realtime violations and allocations. Since M16 both models
carry a modulation matrix with one LFO (docs/MODULATION.md; saved in the state), two factory presets
under `presets/` embedded into the product library and exposed as `factoryPresets()` (hosts browse
them, M17), and the editor a preset bar (docs/PRESETS.md); the standalone app takes `--preset <file
or factory name>`. Replace the
signal path; keep the shape. Placeholders (`{{NAME}}`, `{{SNAKE}}`, `{{DISPLAY}}`, `{{ID}}`,
`{{VENDOR}}`, `{{MODEL}}`, ...) and the `{{#EDITOR}}` blocks are documented in
`tools/keel/keelcli/cmd_new.py`.

`keel new TapeDelay --external --dir C:\work` writes the same product as a project of its own that
builds against an installed SDK (docs/SDK.md): the same files from the same templates, with a
`CMakeLists.txt` that declares the project, calls `find_package(Keel <major.minor> CONFIG REQUIRED)`
and `keel_configure_project()`, and then declares the very same targets. The `{{#EXTERNAL}}` and
`{{#IN_TREE}}` template blocks are the whole difference, and the CLI test holds the product
target declarations to identical text; the external project additionally declares its offline host.
The SDK installs the command line under `share/keel/tools/keel`; run from there,
`--external` is required, because an installed SDK has no `products/` tree to put a product in.

`keel_register_render_model(<library> HEADER <include> FUNCTION <ns::registerFn>)`
(`cmake/keel_render_models.cmake`) records a product's registration function.
`keel_add_render_tool(<target>)` then generates a registration unit and links the libraries into
`keel-render`, which is how `keel validate`, `profile`, `trace` and `params` see the product.
Examples use the same registration mechanism in `examples/CMakeLists.txt`; the root tools build
calls the helper after all examples and products. `KEEL_BUILD_TOOLS` works with examples disabled.
An installed SDK supplies the same helper and renderer sources (docs/SDK.md §2). Call it once,
after every registration; a late registration or second renderer is a configure error. The tool
always lands at `<build>/tools/<Config>/keel-render`, so external products use the installed CLI
with `--build-dir <their-build>` (or `KEEL_BUILD_DIR`). `keel new --external` sets this up by default.

Three names: `keel_render` is the renderer *library* (`keel/render`), `keel_render_tool` the target
that builds the `keel-render` binary, and `keel render`, `profile`, `trace`, `validate` and `params`
the CLI verbs that run it. `cmake --build ... --target keel_render` rebuilds the library and leaves
the binary as it was. The binary carries every registered model's parameter table from link time, so
after a model change a build of the product and its tests alone leaves `keel-render` hosting the old
model. It no longer does so silently (Bad Memory, 2026-09-19): an automation lane that matches no
parameter of the hosted model is a refusal (exit 3) naming the lane, the model, the table it has and
the target to rebuild, and a scenario's optional `"parameters"` list - the ids it was written
against, which `keel profile` and `keel trace` write into every scenario they generate - refuses a
hosted model that lacks any of them. A parameter the model has that the scenario does not list is
noted, or refused with `--strict-parameters`, since either side may be the stale one; the
Instance's own parameters (ids under `keel.`, the bypass) are the same in every binary and are never
counted as unlisted.

## Validation evidence

`keel validate <model> --cycles 100 --report <new-directory>` records automated validation results,
artifact hashes and step logs. `--timeout` bounds each step; unavailable external validators are
explicit skips. Report mode distinguishes complete, partial, failed and unexecuted coverage.
It works with the installed SDK. See [hosts/README.md](hosts/README.md) for the record schema,
exit codes, current scenarios and the boundary between simulated tests and real-DAW evidence.

## The profiler

`keel profile <model>` writes a scenario under `<build>/profile/<model>/` (white noise input for
models with an audio input, a held chord for models with a note port; `--kind` overrides,
`--scenario` supplies your own), renders it with `keel-render --measure --stats-json`, and prints:

```
profile: keel.PolySynth  48000 Hz, 512 max frames, fixed 512, 188 blocks (512..512 frames)
  block time   mean 0.412 ms   p50 0.401   p90 0.470   p99 0.688*   worst 0.913 ms (block 17)
  * p99 from 188 blocks, fewer than 299: too few to be 95 % likely to contain a block above the true 99th percentile
  budget       512 frames = 10.667 ms; worst block 8.6 %, mean 3.9 %
  realtime     0 violations, 0 allocations
  signal       peak -6.1 dBFS, rms -15.8 dBFS, dc 0.000012, non-finite 0
  latency 0 frames, tail 0 frames, dropped automation 0, dropped events 0
```

The percentiles are nearest rank over the per-block times (index ceil(f n) - 1), so for any render
of up to 99 blocks p99 is the worst block. Below 299 blocks - the smallest count whose times are 95 %
likely to include one above the true 99th percentile, `render::kP99TailBlocks` - the p99 carries a
`*` and a line says why, both here and in `keel-render --measure`'s own report. The default profile
(two seconds at 512 frames, 188 blocks) is always marked; `--seconds 4` gives 375 blocks at 48 kHz.
The mark is for the failing side only: at any block count p99 is a point estimate with no confidence
interval.

The statistics JSON (`--stats-json`, `--json` copies it) holds `blocks{count, smallest, largest,
meanMicros, worstMicros, worstIndex, p50/p90/p99Micros}`, `rtViolations`, `allocations`,
`zeroLengthCalls`, `aliased`, `droppedAutomation`, `droppedEvents`, `peak`, `rms`, `dc`,
`nonFiniteSamples`, `latency`, `tail` and `guardCompiledIn`. Numbers are only comparable between
runs on a quiet machine in the same configuration; the Release build measures the product, the
Guarded build additionally reports realtime violations and allocations (docs/BENCHMARKS.md for
the discipline).

The standalone apps carry the same measurement live: `--profile` shows the block-time feed
(`instance.feeds().deadlines`: last, mean, worst, percent of budget, overruns) in the window
title every 500 ms, and prints a `profile:` line per second when headless
(`keel-poly-synth --headless --profile --seconds 5 --output null:output`). The title is the
overlay: it costs no layout and works with every editor.

## The allocation tracer

`keel trace <model>` renders the same generated scenario through the Guarded `keel-render
--trace <n>`: the realtime guard's handler is replaced by one that keeps up to `n` violation
reports, each with its thread, kind (allocation, lock, blocking call, ...) and up to 32 captured
frames, in a preallocated buffer; after the render the reports are deduplicated by their frames
and printed, symbolised through DbgHelp (function, file and line when a PDB is next to the
executable) on Windows and as addresses elsewhere. The exit code is 5 when any violation was
reported, so the command can gate a check-in. Without the guard (a Release build) the command
refuses to run: use `--config Guarded`.

## Parameters and the preset schema

`keel params export <model>` prints the parameter table as text (a column view), JSON (every
field of `params::Spec`: id, name, short name, unit, group, mapping kind, min, max, steps, skew,
default, flags, enum labels, plus the model's bus and note-port counts and categories) or
Markdown (a table for a product's manual), and with `--format schema` the JSON Schema
(draft 2020-12) of the instance state a preset stores (docs/adr/0014): an object with a
`parameters` member holding one plain value per parameter id (numbers with `minimum`, `maximum`,
`default` and a description; stepped kinds get an `enum` of their values and `x-labels`) and the
product's module child with its layout `version`. Hosts, preset editors and documentation tools
consume it; `keel-render --params <model> [--json | --md | --schema]` is the underlying tool.

**Physical units** (KR-03 of the Electrical Abstractions work, 2026-12-10). A parameter whose spec
declares `physicalUnit` (`params::PhysicalUnit`: volt, ampere, ohm, farad, henry, kelvin, hertz or
dimensionless) has a device range. The text and Markdown views show its unit symbol and
"device range (ohm)" among the flags; the JSON view gives every parameter `physicalUnit` ("none"
for an ordinary one) and `deviceRange`, with the symbol as `unit`; the schema adds
`x-keel-physicalUnit`, `x-keel-unitSymbol`, `x-keel-deviceRange` and `x-keel-logarithmic`, and its
`minimum` and `maximum` are then the device range, which a preset load refuses rather than clamps
(docs/PRESETS.md section 1). The bounds are printed as the float the range is held in (500 uA as
0.000500000024), so a hand-written 0.0005 is inside it.

## Benchmarks, packaging, embedding, docs

`keel bench` runs every `*_bench` executable of the build tree (modules, examples, products)
with `--json` into `<build>/bench-runs/<timestamp>/`, then `--compare` runs
`scripts/bench_compare.py` against the configuration's baseline and `--merge` replaces or
appends the run's entries in it (`benchmarks/baselines/*-<config>.json`; pass `--baseline` when a
machine class has several). Merge only from a quiet machine after the `keel_rt_bench --filter spsc`
canary (docs/BENCHMARKS.md).

`keel package "Keel Poly Synth" --app keel-poly-synth --version 1.0.0` zips the product's
`.clap` and `.vst3` bundles and the standalone executable from the Release tree into
`dist/<name>-<version>-<platform>.zip` with a `manifest.json` (every file with size and SHA-256)
inside and next to it; `--readme` adds a file.

`keel package "Keel Poly Synth" --app keel-poly-synth --installer` also writes
`dist/<name>-<version>-<platform>-setup.exe`, a Windows Setup program. It installs the VST3 and CLAP
bundles where hosts look for them and the standalone app with a Start menu shortcut, lists the product
under Settings > Apps, upgrades an earlier version in place and uninstalls exactly what it installed. Its
identity, vendor and version are the product model's Spec as `keel-render` reports it, so the Setup
program cannot disagree with the plug-ins it carries; `--license` shows a licence for acceptance first.
With `--thumbprint` (a certificate in a Windows store, a hardware token's included), `--dlib` (a signing
service) or `--pfx` (a certificate file whose password is in `KEEL_SIGN_PFX_PASSWORD`), every binary is
signed before it is zipped or packed, and so are the uninstaller and the Setup program; release
signatures add `--timestamp-url`. `keel sign` signs and verifies files on its own. The Setup program's
options, exit codes and guarantees are in [INSTALLER.md](INSTALLER.md). macOS signing and notarisation
belong to M11 and Linux packages to M14.

`keel embed ui_assets logo.png font.ttf --out gen/` writes `gen/ui_assets.hpp` and `.cpp`: one
16-byte aligned byte array per file and `namespace keel::resources::ui_assets { struct Entry
{name, data, size}; const Entry* find(std::string_view); std::size_t count(); const Entry& at(std::size_t); }`,
a binary search over names (paths relative to `--root`, forward slashes; just the file names by
default; a name that is not ASCII is stored as its UTF-8 bytes). `--files-from list` adds the
files a UTF-8 list names, one path per line, after any given as arguments. In CMake,
`keel_embed_resources(<target> NAME ui_assets FILES ... [ROOT dir] [NAMESPACE ns])`
(`cmake/keel_resources.cmake`) generates the pair at build time into the target with the include
directory set, regenerating when a file, the set of files or the generator changes. It always
passes the files in a list: on Windows a command longer than cmd.exe's 8,191-character line,
with any path containing a space, reported success when the generator had failed, and the product
kept its previous table (A Moment In Time's 100 presets, 2026-09-23; the ctest
`keel_embed_resources_conformance` builds a set twice that long, and in a tree that built it before
still fails if the table was not regenerated). The list is written at configure time, so FILES are
plain paths (a generator expression is refused there), and NAME is a lower-case identifier without
`__`, which `keel embed` would fold into one. The default UI font still goes
through `scripts/embed_binary.py` (a single symbol); new resources use the table.

`keel docs` renders `README.md`, `STATE.md`, `docs/**/*.md` and the READMEs of `tools/`,
`benchmarks/`, `examples/` and `products/` to a static site (one page per document, a sidebar by
section, a table of contents per page, `.md` links rewritten to the rendered pages, light and
dark themes) with an in-house Markdown renderer (`tools/keel/keelcli/mdrender.py`: headings,
paragraphs, fenced code, tables, nested lists, block quotes, inline code, emphasis, links,
images). No theme assets, no generator dependency; `--open` shows it in the browser.

## Tests

`tools/keel/tests/test_validation_report.py` checks evidence accounting, artifact hashes, missing
validators, subprocess failures, timeout cleanup and report-directory preservation. The CLI's
real-renderer test also collects a report from a path containing spaces and Unicode characters.

`tools/keel/tests/test_cli.py` (ctest `keel_cli_tests`, every preset) checks the Markdown
renderer, the embed generator (a file list with spaces, a non-ASCII name, CRLF and a
byte-order mark; two lists in order; the refusals of an empty or missing list; an output folder
the console's code page cannot spell, run through a pipe as a build runs it), the scaffolder (both kinds, with and without an editor, no
leftover placeholders, refusals), the profile report, the documentation site, and, when
`keel-render` is built, `params`, `profile` and (Guarded) `trace` on the built-in models. The
end-to-end check of the templates is the scaffolded products themselves: `keel new DemoEffect
--kind effect` and `keel new DemoSynth --kind instrument --editor` configure, build warning-free
on MSVC, pass their tests, and pass `keel validate` (the Keel validator host, clap-validator
and the VST3 validator).

## A day with the tools

```
bin/keel new TapeDelay --kind effect --vendor "Acme Audio"
cmake --preset win-msvc && cmake --build --preset win-msvc-guarded --target keel_tape_delay_tests keel_render_tool
bin/keel validate acme-audio.TapeDelay                      # Guarded: host simulations and the format validators
bin/keel trace acme-audio.TapeDelay                         # Guarded: any allocation or lock in process(), with stacks
cmake --build --preset win-msvc-release --target keel_render_tool keel_tape_delay_bench
bin/keel profile acme-audio.TapeDelay --seconds 5           # Release: block times against the budget
bin/keel bench --only tape_delay --compare                  # against the machine's baseline
bin/keel params export acme-audio.TapeDelay --format md --out products/tape_delay/PARAMETERS.md
bin/keel package "Tape Delay" --app tape-delay --installer   # the zip and the Windows Setup program
bin/keel package "Tape Delay" --app tape-delay --installer --thumbprint <sha1> --timestamp-url <RFC 3161 server>
```
