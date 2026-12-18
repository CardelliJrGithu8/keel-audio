# Keel — The installed SDK

Status: M49 (2026-09-10), with the product-tooling slices integrated on 2026-09-14: the renderer a
product builds with `keel_add_render_tool()`, VST3 `moduleinfo.json`, CLAP controller pages,
`keel validate --report` evidence and the generated walkthrough ([GETTING_STARTED.md](GETTING_STARTED.md)).
The DSP and audio-file additions the SDK carries are listed in STATE.md; the stream sampler is
experimental API, and its examples are not installed.

## 1. Building and installing the SDK

The inline `dsp::interp::Linear` finite-extreme repair (2026-10-08) requires recompiling callers
to take effect. It changes no Linear layout or persisted format. Its exact endpoint and rare
widened interior rules are in DSP_DESIGN.md §1. Qualification/adoption evidence is separate:
`Evidence/linear-endpoints-20261008` in the main checkout. Products retain their own pins; a
main-based offer does not contain every independent candidate on another product's lineage.

The additive same-frame spectral callback (`Stft::processLinked`, `LinkedFrameHandler`, ADR-0057)
is carried by the existing spectral headers/library; the isolated candidate's qualification and
integration status is recorded in Evidence/linked-stft-20261007 in the main checkout.
Its class layout changes: rebuild the full SDK
and every consumer together; do not combine an older spectral binary with the newer header.
Legacy per-channel callbacks remain source compatible. Contracts and compiled consumer cases are
in SPECTRAL.md §2 and keel/spectral/tests/linked_stft_test.cpp; no product pin changes automatically.

```
scripts\win-env.cmd cmake --preset win-msvc-sdk
scripts\win-env.cmd cmake --build --preset win-msvc-sdk-release
scripts\win-env.cmd cmake --build --preset win-msvc-sdk-guarded
scripts\win-env.cmd cmake --install %LOCALAPPDATA%\keel-build\win-msvc-sdk --config Release --prefix "C:\Keel SDK"
scripts\win-env.cmd cmake --install %LOCALAPPDATA%\keel-build\win-msvc-sdk --config Guarded --prefix "C:\Keel SDK"
```

`win-msvc-sdk` leaves out the tests, benchmarks, examples, tools and products, and compiles every
public header on its own (`cmake --build --preset win-msvc-sdk-release --target
all_verify_interface_header_sets`), apart from the five headers that declare themselves fragments (§4).
Any build tree installs the same SDK — the developer presets too —
because the install rules cover only the framework. Configurations install side by side into one
prefix; install each one a product will build in.

| Path under the prefix | What it holds |
|---|---|
| `include/keel/...` | every module's public headers |
| `include/keel-third-party/clap`, `.../vst3` | the CLAP and VST3 interface headers a bundle's entry point compiles against; on no other target's include path |
| `lib/<Config>/` | the static libraries of that configuration, the vendored ones included |
| `lib/cmake/Keel/` | `KeelConfig.cmake`, `KeelConfigVersion.cmake`, the exported targets, the product helpers and their templates |
| `share/keel/src/` | the sources compiled into a product's own executables: the test and benchmark mains, the realtime guard |
| `share/keel/tools/keel/` | the keel command line, including scaffolding, rendering, validation and profiling |
| `share/keel/tools/render/` | the offline host sources, compiled with the product's registered models |
| `share/keel/tools/vst3/` | the native Windows factory-metadata tool source, built automatically for VST3 products |
| `share/keel/scripts/` | CLAP and VST3 validator launchers (the validator executables are installed separately) |
| `share/keel/docs/GETTING_STARTED.md` | The Windows effect/instrument walkthrough; runnable examples come from the installed scaffold |
| `share/keel/` | `LICENSE`, `NOTICES.md`, `sbom.cdx.json`, the third-party licence texts the notices point at, `VERSION` |

The prefix can be moved or copied: nothing installed names a path — not the source tree, not the build
tree, not the prefix itself. That is checked, not assumed (§7).

## 2. Using it

The shortest path is to let the installed command line write the project:

```
python "C:\Keel SDK\share\keel\tools\keel\keel.py" new TapeEcho --kind effect --editor --external --dir C:\work
cmake -S C:\work\tape_echo -B C:\work\tape_echo\build -G "Ninja Multi-Config" -DCMAKE_PREFIX_PATH="C:\Keel SDK"
cmake --build C:\work\tape_echo\build --config Release
ctest --test-dir C:\work\tape_echo\build -C Release
```

That project is the one `keel new` writes inside the tree, around a preamble: the same model, tests,
benchmark, presets, editor, `.clap`, `.vst3` and standalone app, from the same templates. By hand, the
smallest product is:

```cmake
cmake_minimum_required(VERSION 3.28)
project(tape_echo LANGUAGES CXX)

find_package(Keel 0.1 CONFIG REQUIRED COMPONENTS clap vst3)
keel_configure_project()

add_library(tape_echo STATIC src/tape_echo.cpp)
target_include_directories(tape_echo PUBLIC include)
target_link_libraries(tape_echo PUBLIC keel::processor keel::params keel::dsp)
keel_target_defaults(tape_echo)

keel_add_clap_plugin(tape_echo_clap MODEL studio::TapeEcho HEADER tape_echo/tape_echo.hpp
  OUTPUT_NAME "Tape Echo" DEPENDS tape_echo)
keel_add_vst3_plugin(tape_echo_vst3 MODEL studio::TapeEcho HEADER tape_echo/tape_echo.hpp
  OUTPUT_NAME "Tape Echo" DEPENDS tape_echo)
```

Call `find_package(Keel)` at the top level of the project: the toolchain facts the helpers read are set
in the scope that finds the package.

| Component | Present when | Targets |
|---|---|---|
| (core) | always | `keel::<module>` for every module, e.g. `keel::processor`, `keel::params`, `keel::dsp` |
| `ui` | the SDK was built with `KEEL_BUILD_UI` | `keel::ui_core`, `keel::ui_widgets`, `keel::ui_bind`, ... |
| `clap` | always on Windows | `keel::formats_clap` and `keel_add_clap_plugin()` |
| `vst3` | always on Windows | `keel::formats_vst3` and `keel_add_vst3_plugin()` |
| `standalone` | always on Windows | `keel::app` and `keel_add_standalone_app()` |

The helpers: `keel_configure_project`, `keel_target_defaults`, `keel_add_clap_plugin`,
`keel_add_vst3_plugin`, `keel_add_standalone_app`, `keel_add_test`, `keel_add_bench`,
`keel_embed_resources`, `keel_add_simd_kernels`, `keel_register_render_model`, `keel_add_render_tool`,
`keel_add_installer_tools`. In a Windows clang-cl build with `KEEL_SANITIZE=address`,
`keel_configure_project` also gives every test registered in the calling directory and below it the
compiler's sanitizer runtime directory first on its PATH, as it does in Keel's own tree (docs/TESTING.md,
Sanitizer legs).

### The product's offline host

New external projects build `keel_render_tool` by default. It contains the product's registered
models plus `keel.Gain`, `keel.Noise` and `keel.Echo`, the diagnostic models in `keel::render`.
There is no dependency on Keel's example products. To add it to an existing SDK project:

```cmake
# registerTapeEcho() calls keel::render::registerModel(); its library links keel::render.
keel_register_render_model(tape_echo HEADER tape_echo/tape_echo.hpp FUNCTION studio::registerTapeEcho)
# Call once, after all registrations, including those in add_subdirectory().
keel_add_render_tool(keel_render_tool)
```

The helper compiles the installed renderer sources and a generated registration unit into
`<build>/tools/<Config>/keel-render`. A late registration or a second renderer is a configure
error. With no registrations the tool hosts only the three diagnostic models. This works with
both single-configuration and multi-configuration generators, including a helper called from
a subdirectory. The product's `keel_target_defaults` and Guarded allocation interposition apply
to the tool too.

Put `<prefix>/share/keel/tools/keel` on PATH, or replace `keel` below with
`python "<prefix>/share/keel/tools/keel/keel.py"`. Run from the external product directory:

```
cmake --build build --config Guarded
keel params list --build-dir build --config Guarded
keel validate example.TapeEcho --build-dir build --config Guarded --no-clap --no-vst3
keel trace example.TapeEcho --build-dir build --config Guarded
cmake --build build --config Release
keel profile example.TapeEcho --build-dir build --config Release
keel params export example.TapeEcho --format json --build-dir build --config Release
keel render scenario.json --out render.wav --build-dir build --config Release
```

Use the registry name printed by `keel params list`. `--build-dir` (or `KEEL_BUILD_DIR`) is
required to select the external product's build; the CLI's historical default still points at
the in-tree MSVC preset. Remove `--no-clap --no-vst3` to include format validation: the SDK
ships the launcher scripts and their diagnostics, while the external validators must be
installed separately. `trace` requires the Guarded configuration of both SDK and product.
Set `KEEL_BUILD_TOOLS=OFF` to omit the renderer from a scaffolded product.

The validator also accepts `--cycles <n> --report <new-directory>` to preserve lifecycle results,
artifact fingerprints and explicit validator skips. The schema and collector ship with the CLI;
[hosts/README.md](hosts/README.md) describes the evidence contract and its limits.

### The product's Setup program

New external projects also build the Windows installer's programs, `keel-pack` and
`keel-installer-stub`, with `keel_add_installer_tools()` beside the renderer; `KEEL_BUILD_TOOLS=OFF`
omits both. They compile from the SDK's installer sources, so a product's Setup program is the SDK's own.
With the product built in Release:

```
keel package "Tape Echo" --app tape-echo --installer --build-dir build --config Release
```

writes the zip and `<name>-<version>-win-x64-setup.exe`, whose identity, vendor and version are the
product model's Spec. [INSTALLER.md](INSTALLER.md) describes the Setup program, its guarantees and
signing. An existing project adds the programs by calling `keel_add_installer_tools()` once, anywhere
after `find_package(Keel)`.

### VST3 metadata

Native Windows VST3 targets now also generate `Contents/Resources/moduleinfo.json`. No extra
product declaration or external tool install is needed: the helper builds the SDK's
`keel-vst3-info` source and queries the completed plug-in factory. This works with
`KEEL_BUILD_TOOLS=OFF` because it is part of producing a complete bundle. When tests are enabled,
CTest checks that metadata still matches the binary. The module metadata and its generator
contract, including cross-compilation opt-out and manual regeneration, are in
docs/PLUGIN_FORMATS.md §5 and ADR-0026.

## 3. What a product has to match

The libraries are static and compiled, so four things are the SDK's rather than the product's choice.
Each is checked, and each failure says what to do.

| | Rule | When it is wrong |
|---|---|---|
| Configuration | Guarded and Release, as installed. RelWithDebInfo and MinSizeRel use Release | Any other configuration — Debug, against a default install — stops at compile time with an `#error`: `KEEL_GUARDED` and `NDEBUG` change inline code, so linking the wrong libraries would break the one-definition rule without a linker error |
| Runtime library | the SDK's, the static CRT | `keel_target_defaults` and `keel_configure_project` apply it; a project that set another is warned |
| Compiler | the SDK's MSVC toolset or a newer one | an older MSVC toolset is refused at `find_package`; so is a different compiler family (clang-cl against an MSVC-built SDK, or the reverse), with a message naming both, unless `KEEL_ALLOW_COMPILER_MISMATCH=ON` turns the refusal back into a warning; the combination is untested |
| SIMD baseline | the SDK's `KEEL_X86_BASELINE` | a different value is refused at `find_package`: the lane width is compiled into the headers |

## 4. The public surface

Every installed header is public in the sense that a product can include it. What is promised about it
depends on where it lives.

| Class | Which headers | Promise |
|---|---|---|
| Stable | every module an example product or the `keel new` templates build on: `base`, `rt`, `simd`, `audio`, `audiofile`, `events`, `dsp`, `state`, `params`, `mod`, `voices`, `processor`, `render`, `presets`, `spectral`, `grains`, `image`, `ui/paint`, `ui/text`, `ui/core`, `ui/gpu`, `ui/widgets`, `ui/bind`, `ui/platform`, `devices`, `formats/*`, `app`, `testing`, `bench` | source compatibility within a minor version (§5) |
| Experimental | modules no shipped product exercises yet: `graph`, `conv`, `ui/hotreload` | may change in any release |
| Internal | anything under a `detail/` directory, and every header marked `// keel:fragment`: a piece another header includes after declaring what it specialises (`keel/simd/vec_x86.hpp`, `vec_neon.hpp`, `vec_pair.hpp`) or a kernel header for per-target units (`keel/dsp/detail/envelope_lane_kernels.hpp`, `voice_lane_kernels.hpp`) | installed because public headers or kernel units include them; a fragment does not compile alone; no promise at all |
| Test support | `keel/processor/testing/*` | stable for tests; not for shipping in a product |

## 5. Compatibility

**Versions.** Keel is 0.x. A minor version (0.1 → 0.2) may break source compatibility; a patch version
(0.1.0 → 0.1.1) does not break it for stable headers. `KeelConfigVersion.cmake` enforces the match: a
product asking for 0.1 accepts any 0.1.z and nothing newer.

**Where the version is declared.** In one place: the `KEEL_VERSION_MAJOR`, `KEEL_VERSION_MINOR` and
`KEEL_VERSION_PATCH` macros in `keel/base/platform.hpp`. **Releasing a new version means editing those
three lines and nothing else.** The root `CMakeLists.txt` parses them to give `project()` its `VERSION`,
and everything else is derived from that: the CMake package version, `share/keel/VERSION`, the bill of
materials, and the `find_package(Keel <major.minor>)` that `keel new` scaffolds into a product. The
header is the source rather than the build because it is what every binary compiles in and what
`keel::presets` stamps into every saved preset as `frameworkVersion` — a number that disagrees with it
is written permanently into a user's files. Each macro must stay on one line, defined exactly once, as
a plain integer with nothing after it; the configure fails by name if that stops being true. Before
2026-09-17 the version was declared twice, in the header and in `project()`, with nothing comparing
them: bumping only `project()` changed the package version, the SDK's `VERSION` file and every product
`keel new` scaffolded, while the compiled binaries and every preset they saved kept the old number, and
no test failed.

**Source compatibility.** Within a minor version, code that compiles against a stable header keeps
compiling. Removing or changing a stable API waits for a minor version; where it can, it is marked
`[[deprecated]]` with its replacement for at least one release before that.

**Deprecated.** Since 2026-09-16, `dsp::DelayLine::allocate(maxDelayFrames)` and the two `dsp::SincTable`
constructors without a `const base::NonRealtime&` first argument (docs/REALTIME_SAFETY.md L1). The token forms
replace them, and the old forms go at 0.2.

Since 2026-09-30, the forms of the edit queue and of the pipeline's echo rule, which the parameter-path review of
that date replaced (ADR-0007's amendments). They go at 0.2:
- `params::ValueStore::popEdit(out)`. Edits now wait per parameter and are never dropped, and `drainEdits(sink)`
  hands them over, the sink returning true for each event it takes. `popEdit` still works: it takes the same events,
  one at a time and in the same order.
- `ValueStore(nrt, table, editQueueCapacity)`. There is no queue to size, so the capacity is ignored; use
  `ValueStore(nrt, table)`.
- `ValueStore::droppedEdits()` and `processor::ControlBridge::droppedEdits()`. They are always 0 now.
  `refusedEdits()` counts the events a sink put off for a later drain.
- `params::Pipeline::expectEcho` does nothing, `Pipeline::echoPending` is always false and
  `PipelineConfig::echoTimeoutBlocks` is ignored. The VST3 adapter recognises a host's echoes by value. Nothing
  replaces them.

Since 2026-10-03, `render::RenderOptions::publishSnapshots`, which goes at 0.2. `processor::Instance` now publishes
the parameter snapshot after every block it processes and every flush it runs (ADR-0007's amendment of that date),
so the option is ignored and the renderer no longer publishes a second time when it is true. The one change of
behaviour a caller can see: false no longer keeps a render from publishing. Nothing in Keel or its products read
the snapshot mailbox expecting a render to leave it empty, and the audio a render produces is the same bit for bit.
A product that published by hand after `Instance::process` - Chaos Engine's workaround - now publishes twice in a
row, which costs the copy once more and changes nothing else; the call can go once the product builds against a
Keel with this change. A `params::Pipeline` used without an Instance still needs its owner to publish (pipeline.hpp).

**How a deprecation reaches a product.** A product built with `keel_target_defaults` treats warnings as errors, so a
plain `[[deprecated]]` would stop it from compiling, which is the break the policy above rules out. Stable headers
therefore mark a deprecation with `KEEL_DEPRECATED(message)` (keel/base/platform.hpp). It becomes `[[deprecated]]`
only where `KEEL_WARN_DEPRECATED` is defined:
- **Keel's own build.** Calling a deprecated API is an error there.
- **A product surveying what it still calls.** Configure with `-DKEEL_DEPRECATION_SURVEY=ON`. That defines
  `KEEL_WARN_DEPRECATED` **and** keeps the build going past the first deprecated call, so one configure lists all of
  them. Turn it off again afterwards; it is a throwaway tree, not a way to build.

  Defining `KEEL_WARN_DEPRECATED` by hand does **not** give you that list. A product builds with warnings as errors,
  so every deprecated call is an error: the compiler reports the ones in the file it is compiling and the build then
  stops at that file. One file's worth per configure, so a dozen files is a dozen cycles — a different job from the
  survey this section used to promise. Found on 2026-09-18 by a product walking its own migration.

  One asymmetry, stated because it is not silent: clang and clang-cl demote just that diagnostic, so a survey there
  keeps every other warning fatal. MSVC has no "warn but do not error" for a single warning under `/WX`, so a survey
  build gives up warnings-as-errors for the target and says so at configure time.

The SDK leg compiles the deprecated forms in an external product with the default flags, and checks that they
behave as their replacements.

**Binary compatibility.** None is promised. The libraries are static; a product is rebuilt against
each SDK release with a compatible toolset (§3). A product never mixes libraries from two releases.

**State compatibility.** Saved state and preset files carry a format version and a per-module schema
version (docs/PRESETS.md, `state::Schema`). A newer Keel loads older state through the module's
migrations; an older Keel refuses newer state (`VersionTooNew`) rather than misreading it. This holds
across minor versions, not only within one: a user's projects outlive the SDK they were saved with.

**Plug-in identity.** A product's `processor::Spec::id` is its identity to every host. The VST3 class
id is derived from it (`formats::vst3::classIdFor`) and the CLAP id is it, so changing a shipped id
makes hosts see a different plug-in and lose every project that used the old one. Never change it.

**Parameter identity.** A parameter is identified by the string in `params::Id::of("...")`; the hash
of that string is what automation and presets store. Display names, units and ranges may change; the
id string may not, once a product has shipped.

## 6. Not in the SDK yet

- **The format validator executables.** Install clap-validator and the VST3 SDK validator separately;
  the installed launcher scripts explain where to find them.
- **Debug in the default install.** Install a Debug configuration to build products in Debug.
- **macOS and Linux.** The layout is written to carry over; it has not run there.
- **The stream and pitched sampler examples.** Their API is experimental; the SDK leg builds them from
  the source tree against the installed SDK (`--examples`).

## 7. How it is verified

**In every build leg**, `keel_check_install` installs that leg's configuration to a scratch prefix whose
path has a space in it and audits it with `scripts/sdk_audit.py install`: no installed text file names
the source tree, the build tree or the prefix; every include in every installed header resolves inside
the SDK; no vendored library's header reaches a public interface, and the plug-in ABIs only from the
format adapters' headers; a header marked as a fragment is included by exactly what its marker names
and nothing else; the package, the helpers and every licence text the notices point at are present; and the prefix agrees
with itself about which Keel it is — `share/keel/VERSION`, the installed header's `KEEL_VERSION_*` macros
and the CMake package version are the same three numbers, so a prefix that two releases wrote into is
refused rather than built against. For a package explicitly built with UI disabled, the audit omits only
plain UI includes directly guarded by `#if KEEL_HAS_UI`. Unknown or complex conditions and unconditional UI includes remain
checked; `keel_sdk_audit_selftest` checks that distinction.

**The SDK leg** is `scripts\win-env.cmd python scripts\sdk_smoke.py`. It builds the `win-msvc-sdk`
preset in Release and Guarded, compiles every public header on its own, installs both configurations
into a prefix outside the source tree with a space in its path, and audits it. Then, with the keel
command line *the SDK installed*, it scaffolds an effect and an instrument, each with an editor;
configures each with nothing but `find_package(Keel)` and `CMAKE_PREFIX_PATH`; builds Guarded and
Release; runs their tests in both; checks that the `.clap`, the `.vst3` and the app exist; searches the
binaries for the source tree, the SDK build tree and the prefix, in ASCII and UTF-16; runs the app with
`--help`; and runs the VST3 SDK validator and clap-validator on the Release bundles.

**Also in the SDK leg.** The installed CLI runs from each product's directory in both
configurations: exact model discovery (no examples or other product), parameter export including
controller pages, offline validation with an evidence report, profiling with nonzero audio, finite
output and zero realtime counters, and a byte-identical render replay; Guarded also runs `trace`. The
generated `preview.py` walkthrough renders audible automation, reopens saved state without automation
in two fresh processes and, in Release, packages the product. Each product's `moduleinfo.json` is
checked against its VST3 factory, deleted and regenerated by building the plug-in target alone, and
found in the package; a separate single-config build makes the metadata with the renderer and tests
disabled. A project with no product builds the renderer from a subdirectory, and late registrations
and duplicate renderers fail at configure time. An independent C-ABI probe loads each CLAP bundle and
compares its remote-control pages with the renderer's export. Each product's Release build makes its Setup program
with the installed CLI, installs it under a test root and uninstalls it (INSTALLER.md §9).

`--examples` adds the example consumers: the installed rate converter and curve shaper, and the
stream and pitched samplers from the source tree, each built against the installed SDK and compared
with an independent reference. `--require-validators` turns an unavailable validator from a skip into
a failure. `--sdk-build-dir` selects an alternate SDK build directory; `--staging` the scratch prefix,
products and logs. **From a worktree, pass `--sdk-build-dir`**: the default is the preset's own
`%LOCALAPPDATA%\keel-build\win-msvc-sdk`, which every checkout shares, so the leg otherwise fails at its
first step with "does not match the source used to generate cache" against whichever checkout configured
that tree last (the same reason every other preset is configured with `-B`; CLAUDE.md, "Build trees"). Every verdict is written to `results.json` in the staging directory, beside the
per-step logs, each of which records its command and exit code.

**The upgrade exercise** is `scripts\win-env.cmd python scripts\sdk_upgrade.py` (M63-A2), run by hand rather
than in a leg because it builds two SDKs. It builds and installs this checkout as version A; copies the source,
bumps the three `KEEL_VERSION_*` macros to the next minor - the whole edit, since ADR-0052 made that header the
only declaration - and builds and installs the copy as version B; audits both prefixes and asks each what version
it is rather than telling it. With A's *installed* command line it scaffolds an external effect, builds it against
A and records what an upgrade must preserve: every parameter and controller page, the VST3 class id and CLAP id
from `moduleinfo.json`, and a rendered WAV. It then configures the unchanged product against B, which must be
refused with a message naming both versions (`keel new` pins `find_package(Keel <major.minor>)` and the package's
version file is `SameMinorVersion`); configures it with clang-cl against A, which must be refused with a message
naming both compilers; changes the one pinned line to B's minor, rebuilds with no other edit, and compares. On
2026-09-18, 0.1.0 against a synthetic 0.2.0: 33 verdicts, none failed, and the render was bit-identical. What it does
**not** establish: anything about state across versions - a newer Keel loading older state, an older one
refusing newer state - because no tool yet saves state from one build and loads it in another; Guarded;
clang-cl as the product's compiler; and, since B is this source with its version bumped, that a real next minor
keeps a product compiling. It proves the machinery that would show if one did not.

What does exist for state is evidence within one source tree. The version-1 wire contract is frozen
in a hand-authored fixture, written by hand rather than by `save()` and not taken from a released
binary (`processor_frozen_v1_state_fixture_preserves_parameter_identity` in
`keel/processor/tests/instance_test.cpp`). State from a newer framework or module schema is refused
with `VersionTooNew` (`processor_state_round_trip_restores_parameters_and_model_state` in the same
file checks the refusal codes). A refusal before any model code runs, a newer module version or a
missing migration, leaves the parameters, the model and unsaved edits as they were
(`processor_rejected_schema_load_preserves_state_and_dirty_edits`). Since 2026-09-24 a refusal from
`Model::load` itself leaves the parameters, what the audio hears and the unsaved-edits flag as they
were, while whatever the model changed before refusing stays the product's (ADR-0027;
`processor_a_model_refusal_leaves_the_parameters_and_the_sound_as_they_were`). The SDK leg reopens a saved state in two new processes and
requires the same parameters and bit-identical renders (`check_preview` in `scripts/sdk_smoke.py`).
A cross-build state check inside `sdk_upgrade.py` would prove nothing while A and B share their
source, since B's loader is A's. A real cross-version check needs state saved by a real older
release, so state across versions stays not established.

A product's own DSP versions are a separate matter from Keel's (ADR-0054, 2026-10-03). A product that ships a
fix which changes its sound declares `Spec::engine`; its state names the version it plays on, and every load,
a preset's included, plays on that version. A model whose product plays more than one version takes its state
with `load(tree, context, engine)`, which the Model concept accepts in place of `load(tree, context)`. Every
existing product compiles unchanged and, at version 1, saves the bytes it always did
(`keel/processor/tests/engine_version_test.cpp`).

**Results, 2026-09-14**, after the review of Codex's work: MSVC 19.44 with UI enabled, the SDK preset built without warnings; the default leg passed 152 checks (2 informational: the Guarded binaries' path reports), skipped none and failed none; with `--examples --require-validators` it passed 316 (2 informational), skipped none and failed none. The VST3 SDK validator passed 47 and 47 tests with no failure on the two external products; clap-validator passed 35 (effect) and 37 (instrument) with no failure and 0 warnings. The install audit reported: sdk_audit: OK (434 text files, 218 public headers of which 5 fragments, 9 licence texts; configurations: guarded, release). Every verdict is in the staging directory's `results.json`.

**Original M49 results, 2026-09-10** (MSVC 19.44, CMake 3.31, the prefix `%TEMP%\keel sdk smoke\Keel SDK`):

| Step | Result |
|---|---|
| SDK build, Release and Guarded | no warnings |
| Public headers compiled on their own | 205 of 210; the other 5 are the declared fragments, and none of those was compiled alone |
| Install audit | 406 text files, 210 headers, 9 licence texts: nothing names the source tree, the SDK build tree or the prefix |
| Products scaffolded by the installed CLI | an effect and an instrument, each with an editor |
| Configured through `find_package(Keel)` alone; built in Guarded and Release | both products, both configurations |
| Their tests | pass in both configurations |
| VST3 SDK validator, Release bundles | 47 passed, 0 failed, for each product |
| clap-validator, Release bundles | the effect 35 passed, 0 failed, 7 skipped; the instrument 37 passed, 0 failed, 5 skipped |
| Release `.clap`, `.vst3` and app | no path to the source tree, the SDK build tree or the prefix, in ASCII or in UTF-16 |
| Guarded `.clap`, `.vst3` and app | paths present: reported, not failed (below) |

**What a Guarded artifact carries.** Guarded is the developer configuration — contract checks and the
realtime guard on — and never the one that ships. Each Guarded bundle measured contains the Keel source
tree's path 24 times in ASCII and 32 times in UTF-16, and the SDK prefix 7 or 8 times. The ASCII source
paths are `__FILE__` in Keel's own contract checks, compiled into the SDK's Guarded libraries; the
UTF-16 ones are the C runtime's `assert()` in the vendored C libraries, which Guarded compiles without
`NDEBUG`; the prefix is `__FILE__` in installed headers and the guard source, compiled in the product's
own build. MSVC has no documented way to trim `__FILE__` (docs/adr/0024 records the probe), so the leg
holds Release to naming nothing and reports what Guarded names. Ship Release.

**A check that stays on in Release** - `KEEL_VERIFY`, or one like `base::Mutex`'s re-entry check - names its
file through `KEEL_CONTRACT_FILE` (`keel/base/assert.hpp`): `__FILE__` in Debug and Guarded, a placeholder naming
no path everywhere else. On 2026-10-06 the re-entry check passed `__FILE__` itself, and this leg found the source
tree's path once in each smoke product's Release `.clap`, `.vst3` and app. `scripts/check_layering.py` now fails a
raw `__FILE__` in a module's or a format adapter's sources, so the four legs catch it too.
