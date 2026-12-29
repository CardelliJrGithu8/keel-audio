# Keel

**Free for noncommercial use only.** Commercial use requires a [paid licence](COMMERCIAL.md).

Keel is a C++20 framework for building audio products: CLAP and VST3 plug-ins, standalone
applications, instruments, samplers, and granular and spectral processors. It was designed from first
principles around three rules:

- **Realtime safety is enforced.** Nothing on an audio path allocates, locks, blocks or waits without
  a bound, and a guarded build checks it (`docs/REALTIME_SAFETY.md`).
- **Output is deterministic.** A product's audio does not depend on the host's block sizes or on the
  number of worker threads.
- **Claims come with evidence.** DSP documents carry measured accuracy, cost and limits. The test
  suite and benchmarks back them up.

Keel is developed by Cardelli Plugins, which builds its own commercial plug-ins on it.

> **Status: 0.1, early public release.** The API is still moving. Windows (MSVC and clang-cl) is the
> platform exercised most. The macOS and Linux presets exist but have had much less use. Expect
> rough edges there, and please report them.

## What is in it

| Area | Modules |
|---|---|
| Core | `keel::base` (platform, jobs, errors), `keel::rt` (lock-free primitives), `keel::simd` (runtime dispatch), `keel::audio`, `keel::events` |
| Processing | `keel::processor` (the product model), `keel::params` (the parameter pipeline), `keel::graph` (compiled graphs and multicore execution), `keel::voices`, `keel::mod` (modulation matrix, envelopes, LFOs, MSEGs, MIDI learn) |
| DSP | `keel::dsp` (filters, oscillators, antialiased waveshaping, dynamics, FDN reverb, rate conversion, loudness and true-peak metering), `keel::spectral` (FFT, STFT, phase vocoder), `keel::conv` (zero-latency partitioned convolution), `keel::grains`, `keel::sampler` |
| Data | `keel::state` (versioned state with migration), `keel::presets` (factory and user libraries), `keel::audiofile` (WAVE, AIFF, FLAC), `keel::image` |
| UI | A retained, GPU-rendered UI with its own text stack, widgets, parameter binding, themes, undo, and accessibility (UI Automation on Windows) |
| Formats | CLAP, VST3 and a standalone application shell with audio and MIDI devices |
| Tooling | The `keel` command line: scaffold a product, validate bundles, render offline, profile, trace realtime violations, run benchmarks, and package an installer |

## Quick start (Windows)

You need Visual Studio 2022 with the C++ workload, CMake 3.28 or later, Ninja and Python 3.11 or
later. LLVM 20 or later is optional; it adds the clang-cl leg.

```bat
git clone https://github.com/CardelliJrGithu8/keel-audio.git
cd keel-audio
scripts\win-env.cmd cmake --preset win-msvc
scripts\win-env.cmd cmake --build --preset win-msvc-guarded
ctest --preset win-msvc-guarded
```

`scripts\win-env.cmd` finds Visual Studio and loads its environment, so these commands work from an
ordinary prompt. On Windows the build trees go under `%LOCALAPPDATA%\keel-build\<preset>`, to keep
object files out of synchronised folders.

The examples under `examples/` build as `.clap` and `.vst3` bundles and as standalone applications.
They are a gain/filter chain, a polyphonic synth, a sampler, a granular sketch, a spectral freeze
and a UI demo.

Then build a product of your own against the installed SDK. Follow
[docs/GETTING_STARTED.md](docs/GETTING_STARTED.md); `keel new` writes a complete project, with an
editor, presets, tests and an offline preview render.

## Documentation

| Start here | |
|---|---|
| [docs/GETTING_STARTED.md](docs/GETTING_STARTED.md) | Build an external effect and instrument with the SDK |
| [docs/BUILDING.md](docs/BUILDING.md) | Prerequisites, presets, configurations and options |
| [docs/SDK.md](docs/SDK.md) | Installing Keel as an SDK and using it with `find_package(Keel)` |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Rings, modules, thread model, block lifecycle, memory model, adapters |
| [docs/REALTIME_SAFETY.md](docs/REALTIME_SAFETY.md) | The realtime rules and how they are enforced |
| [docs/PLUGIN_FORMATS.md](docs/PLUGIN_FORMATS.md) | CLAP, VST3 and standalone builds and their validation |
| [docs/UI_DESIGN.md](docs/UI_DESIGN.md), [docs/VISUAL_SYSTEM.md](docs/VISUAL_SYSTEM.md) | The UI, its renderer, widgets, themes and looks |
| [docs/TOOLING.md](docs/TOOLING.md) | The `keel` command line |
| [docs/TESTING.md](docs/TESTING.md), [docs/BENCHMARKS.md](docs/BENCHMARKS.md) | Test layers, sanitizers, fuzzers and benchmark policy |
| [docs/adr/](docs/adr/README.md) | Architecture decision records |

Each DSP area has its own document: dynamics, modulation, spectral processing, convolution, grains,
waveshaping, rate conversion, loudness metering, the reverb and the stream sampler. All are under
`docs/`. Some documents keep the dated notes they were written with, including mentions of the
Cardelli Plugins products that drove a feature. Those products are not part of this repository.

## Platform status and known issues

Windows with MSVC is the supported platform. The Guarded and Release builds and their tests pass
there, locally and on GitHub's hosted Windows runners, as does the SDK install-and-consume leg.

The other CI legs do not pass yet. Pushes and pull requests skip them; run them by hand from the
Actions tab ("Run workflow"). Fixes are welcome:

- **clang-cl and Clang 20** (Windows and Linux): `-Wfunction-effects` reports a `nonblocking`
  attribute that does not match its declaration, at `keel/graph/src/builtin_nodes.cpp:84` and
  `keel/graph/src/oversample_group.cpp:298`.
- **GCC 13** (Linux): `ops_test.cpp:93` fails with a conversion error under `-Werror`.
- **Clang 18** (Linux): the `dsp_allpass_runs` tests fail.
- **macOS**: not yet built on a hosted runner.
- **ODR audit** (Windows MSVC): the audit step fails on the hosted runner.

## Licence

This revision is source-available under the [Cardelli Noncommercial License 1.0](LICENSE).
You may use, modify and share it for noncommercial purposes under those terms.
For commercial use, including internal business use and building commercial products,
[request a paid licence](COMMERCIAL.md) from Cardelli Plugins before starting.
Earlier versions remain available under the terms granted for those versions.

Third-party components under `third_party/` keep their own permissive licences. Their notices are in
[NOTICES.md](NOTICES.md).

## Contributing

Issues and pull requests are welcome. Read the [contributor terms](CONTRIBUTING.md)
before submitting a contribution.
