# Keel — Testing

Status: M1 (2026-09-03). See docs/adr/0016 for the policy and docs/REALTIME_SAFETY.md for the realtime rules the tests enforce.

## Layers

| Layer | Where | Runs |
|---|---|---|
| Unit tests | `keel/<module>/tests/*_test.cpp`, collected into `keel_<module>_tests` | every configuration, every preset |
| Ported Catch2 suites | `keel/<module>/tests/catch/*.cpp`, collected into `keel_<module>_catch_tests` (`keel_add_catch_tests`); Catch2 v3.7.1 is vendored under `third_party/catch2` | every configuration; guard-dependent cases skip outside Guarded |
| Per-target SIMD tests | `keel/simd/tests/kernels/vec_lanes.cpp`, compiled once per instruction-set target through `keel_add_simd_kernels` | every configuration; a unit skips itself on hardware that lacks its target |
| Verification suites | `examples/reference_chain/tests/reference_chain_test.cpp`: the M3 acceptance criteria measured through the offline host (harmonic levels against theory, filter magnitude against the analytic transfer function, sample-accurate gain ramps, block-partition independence, realtime vs offline bit identity); `examples/poly_synth/tests/poly_synth_test.cpp`: the M9 product (notes, stealing, unison, per-note expression, the matrix in the state, bit-identical output of a score across block plans, the voice kernels lane by lane against the scalar voice bit for bit and the batched product against the scalar one (M28), realtime safety; docs/MODULATION.md §5); the dsp harness suite checks the oscillator and FFT against their own theory (docs/DSP_DESIGN.md §1, measurement method) | every configuration |
| Tile tests | `keel/ui/paint/tests/raster_test.cpp` (`ui_raster_tiles_are_the_dense_mask_with_the_interior_uniform`: the tiles against the dense mask byte for byte over eight shapes and three tile sizes, the segment kinds each shape must produce), `keel/ui/gpu/tests/renderer_test.cpp` (the six-band scene as tiles against dense, pixel for pixel, with a fraction of the upload from a page pinned at 1 024; a stroked wave storing its mixed tiles alone) | every configuration |
| Parity widget tests | `keel/ui/core/tests/scene_test.cpp` (tooltips: the delay in frames, hiding on input, the scene framing while one is pending, semantics naming), `keel/ui/core/tests/item_tooltip_test.cpp` (a tooltip for each thing an element paints, `Element::tooltipAt`: another thing hides it and waits a whole delay, the same thing changes nothing, an empty one shows nothing and asks for no frames, through transparent and target children, again when the things move and the element says so, the thing and its text read when it shows, the hover ending with its element, the switch, the wrapping and the placement, the plain path unchanged, and two pictures left in the working directory), `keel/ui/widgets/tests/widgets_test.cpp` (the popup's placement below and above its anchor and its closing, the menu's highlight, activation and dismissal by pointer and keys, the dropdown's keys, wheel and menu, the scroll view's wheel, thumb, track, keys, clipping and the focus revealed, the tabs' pages by pointer and keys with hidden pages out of the focus order, the text area's lines, keys, history, clipboard and read-only mode, its wrapping, scrolling and pointer placement, the path field's dialog, its dropped file and its filters; the gallery carries a dropdown, tabs, a text area and a path field), `keel/ui/core/tests/scene_test.cpp` (a dropped file routed to the element that takes it, the target left and cleared, the file dialog deferred to the host and dropped when its asker leaves the scene), `keel/ui/platform/tests/window_test.cpp` (the Windows drop target driven with a data object of the test's own: the dragged list read as CF_HDROP, the effect reported back, the drag left; the dialog request queued and dropped with the window), `keel/ui/bind/tests/preset_browser_test.cpp` (import through the host's dialog and through a dropped file, export, a file that is not a preset), `keel/ui/bind/tests/binding_test.cpp` (a dropdown bound to a stepped parameter, host values back through polling) | every configuration |
| Batch tests | `keel/dsp/tests/envelope_lanes_test.cpp` (the envelope lanes against `dsp::Adsr` bit for bit over eight schedules and five thousand ticks), `keel/mod/tests/mod_test.cpp` (`mod_batched_envelopes_and_sums_agree_with_the_scalar_path`: the batched runtime against the scalar edition bit for bit on every target, both ticked in lockstep), `examples/poly_synth/tests/poly_synth_test.cpp` (the voice lanes and the batched product, M28), `keel/grains/tests/grains_test.cpp` (the grain batches, M20 and M29) | every configuration |
| Adapter tests | `formats/clap/tests/clap_adapter_test.cpp`: an in-process fake CLAP host drives the entry, factory and every extension of the adapter, with the realtime probe around `process`. `formats/vst3/tests/vst3_adapter_test.cpp`: fake VST3 host objects (application, component handler, streams with attributes, parameter queues, event lists) drive the factory, buses, parameters, processing, state, edits, note expression, the program list with its data and attributes, and the view (docs/PLUGIN_FORMATS.md §5). Both adapters' 64-bit tests run the same input through both widths and require the output to agree BIT FOR BIT, because a boundary conversion is all that separates them; each half of the conversion is proven by removing it (docs/PLUGIN_FORMATS.md §6) | every configuration |
| Device and standalone tests | `devices/core/tests/`: the null backend, the manager, and on Windows the WASAPI and WinMM backends against the machine's real endpoints (silent shared streams for a few hundred milliseconds; exclusive mode and MIDI input opens only with `KEEL_TEST_EXCLUSIVE=1` / `KEEL_TEST_MIDI_IN=1`; a machine without endpoints skips; a refused open prints the backend's reason, and an endpoint held in exclusive mode refuses every other open as `Busy`; see [Device suites under load and contention](#device-suites-under-load-and-contention)). `formats/standalone/tests/`: the host over deterministic null and fault-injecting backends. `app/tests/`: command line, configuration, a headless run on the paced null backend (docs/DEVICES.md §8) | every configuration |
| Convolution tests | `keel/conv/tests/conv_test.cpp` (the scheme's offsets and coverage, exactness against a double-precision direct convolution at zero latency, bit-identical output under five block plans and for 0/1/2/4 workers with an 18 000-tap response, the true-stereo matrix against exact delays and a response swap, silence for null and mismatched responses with realtime safety, a 60 000-tap response reproduced from an impulse) and the resampling quality table `keel/dsp/tests/resampling_quality_test.cpp` (droop, images, stopband and transition-band aliases, latency for 2x/4x at 31/63/127 taps, bounded for the default) | one `keel_conv_tests` suite; the table inside `keel_dsp_tests` |
| Grain tests | `keel/grains/tests/grains_test.cpp` (the pool's slot lifetime and sequence numbers, Rate births on the absolute grid under 32- and 7-frame splits, derived randomness reproducible per seed and purpose-stable, a gate arming at its frame and external triggers, the four steal policies, a grain rendered to exactly its length under its window with exact hard pans, a grain born mid-segment starting on its own frame in both paths, reversed grains and out-of-range silence and NaN sanitising, the live ring, bit-identical output under five block plans and for 0/1/2/4 workers, the gain ramp on the period, the snapshot, the batched path against the scalar loop on every compiled target, the kernels' sparse edition bit-identical to the lanes, realtime safety, and a job given up while a worker source's participant holds its partitions: the engine off the pool until it lets go and the late partitions touching nothing, the grains that missed frames retired and the rest bit-identical to an engine that never lost a job on the batched path and the scalar loop, the grains born after a held stall an uninterrupted engine's, a reset in between; docs/GRAINS.md §5) and `examples/granular_sketch/tests/granular_sketch_test.cpp` (a cloud from a live tone that holds frozen after the input stops and drains unfrozen, mix 0 is the dry input, fixed/random/pathological plans and in place compared exactly with no violations or allocations) | one `keel_grains_tests` suite, one `keel_granular_sketch_tests` suite |
| Spectral tests | `keel/dsp/tests/fft_test.cpp` (every size against a direct DFT, every compiled target, the real transform against the complex one to 8192), `keel/spectral/tests/spectral_test.cpp` (window sums, the frame ring's fixed latency, exact reconstruction for five window/hop pairs, bit-identical output under five block partitions, a stable tone through the vocoder locked and unlocked, a frozen tone after the input stops, shift and scale of a tone, the operators, two-tone peak picking and resynthesis, realtime safety), `keel/spectral/tests/voice_shifter_test.cpp` (the sampler voice's pitch shifter, with the cases it came with from Spectral Scrambler: pitch moved and speed kept at both window lengths, no onset delay, ratio 1 transparent, formant mode, what each length costs, start/seek/pull under the realtime guard; and a seek that is a fresh start and voices taking turns on one context, both bit for bit; docs/SPECTRAL.md §8) and `examples/spectral_freeze/tests/spectral_freeze_test.cpp` (the identity delayed by the latency, a held tone, an octave shift, fixed/random/pathological plans and in place compared exactly, no violations or allocations) | one `keel_spectral_tests` suite, one `keel_spectral_freeze_tests` suite |
| Metering tests | `keel/dsp/tests/loudness_test.cpp` and `loudness_compliance_test.cpp` (the K-weighting against the published 48 kHz coefficients and the analog prototype at every rate, the time grid, bit-identical readings under eight block partitions at two rates, reset and integration control, silence and non-finite input, the gating error of the fixed histograms inside its derived bound over an hour-long programme with no allocation, realtime safety, and EBU Tech 3341 cases 1-6 and 9-14 and Tech 3342 cases 1-4 generated from the documents' definitions), `true_peak_test.cpp` and `true_peak_quality_test.cpp` (the Annex 2 factor and latency, a quarter-rate sine at 45 degrees read at 0 dB, the under-read of steady tones and bursts inside the declared bound, the interpolator candidates measured, Tech 3341 cases 15-23, block-partition and channel independence, realtime safety) (docs/LOUDNESS_METERING.md §5) | every configuration; the realtime probes in Guarded |
| Reverb tests | `keel/dsp/tests/fdn_reverb_test.cpp` and `fdn_reverb_quality_test.cpp` (prepare validation and prime line lengths, the impulse's shortest path and its decay, sixty seconds at extreme settings bounded and finite, freeze holding a tail within half a decibel for thirty seconds, bit-identical output for every block plan and after reset, click-free automation sweeps, exact silence at the end of a tail, non-finite and huge input, realtime safety, the low- and high-band T60 against the settings at 44.1, 48 and 96 kHz, echo density, stereo decorrelation and mono at width 0, and the tail estimate against a 90 dB decay) (docs/ALGORITHMIC_REVERB.md §4) | every configuration; the realtime probe in Guarded |
| Dynamics tests | `keel/dsp/tests/peak_window_test.cpp`, `gain_reduction_curve_test.cpp`, `level_detector_test.cpp`, `linked_compressor_test.cpp` and `lookahead_limiter_test.cpp` (the window against brute force; the curve against the published equations; ballistics at three rates; the compressor's static curve, keys, key high-pass, linking, lookahead latency and automation; the limiter's ceiling on every output sample and its true-peak overshoot against the derived bound; block partitions, reset, non-finite input and realtime safety) (docs/DYNAMICS.md) | every configuration; the realtime probes in Guarded |
| Multicore tests | `keel/rt/tests/executor_test.cpp` (levels, serial and parallel runs bit-identical for 0..7 workers, the activation rule, a worker's timeout as the job's result and a dispatched set held until every worker has left (M27, through `keel/rt/testing/controlled_worker.hpp` and the pool's `beforeRun` probe), a host-style indexed source, a stalled worker abandoning a block and recovering, realtime safety of a block with an own pool); `keel/rt/tests/task_set_transition_test.cpp` (a participant late for one job against `begin()` starting the next, both entering whenever it reads an even job number and aimed just after each `begin()` the audio thread announces, with the audio thread's stores still pending: no task may run for a participant that entered another job, out of its level order or other than once in its own job's context, and no job may be abandoned; at least 300 ms and 10 000 jobs and late entries each, and `KEEL_TEST_TRANSITION_MS`, `_LINES`, `_PAUSES` and `_LATE` vary the run; 2026-10-02, docs/MULTICORE.md §2, the transition); `keel/graph/tests/parallel_test.cpp` (the task partition, bit-identical output for every worker count, a stalled node deferring adoption, realtime safety); the poly synth worker sweep and its four late-job tests (a chunk task stopped just after its check by the chunk probe while the next block runs, a job held and reclaimed, the voices that missed frames, a reset during the hold; docs/MULTICORE.md §4); the CLAP thread-pool test (docs/MULTICORE.md) | every configuration |
| Conformance tests | `tests/conformance/`: `rt_guard` (injects an allocation, a lock and a file open inside a realtime scope and expects each to be reported; since 2026-09-30, on Windows, also a raw `std::mutex`, `std::recursive_mutex`, `std::shared_mutex`, a condition-variable wait, a critical section, an SRW lock, a sleep and a handle wait, each reported once and trylocks not at all - none of them was reported before); `processor` (ctest `keel_processor_conformance`, see `processor_conformance.hpp`). It checks scripted automation, bypass and notes, every output bus under the nine standard plans, zero-frame calls that write nothing, a refused silent reference, reset determinism after notes, the state round trip including a model's own state in both contexts a host saves (a project brings back every parameter; a preset brings back what it carries and must leave `params::NotInPresets` parameters and the bypass as the fresh instance had them, then sets them equal before the renders compare; since 2026-09-28, for Virtual Theremin, whose script moves session parameters, with a model that saves part of its sound only in presets held failing the project trip in a silent context), session state kept out of presets and through a preset load where the model declares it (`Script::editSessionState`; a session-state model, with its two wrong forms held failing in a silent context), and layout negotiation. Instantiated for the gain model (plain, with latency, and wrapping the clipper with both curves, the rate converter and both waveshaper curves), the reference chain, the granular sketch, the spectral freeze, the echo and noise models in two configurations each, and `graph::PlanModel` (two input and two output buses, a 2x group, a runtime-bypassed node, a feedback edge). Also the poly synth, whose script carries 106 events: notes, a chord, pitch bend and channel pressure; `dsp` (ctest `keel_dsp_unit_conformance`: the DSP-unit template for AdaaClipper in float and double with both curves, AdaaWaveshaper with piecewise and cubic curves, FdnReverb, LoudnessMeter, TruePeakDetector per sample and per run, Oversampler at 2x and 4x, RateConverter 1:2 then 2:1, PolyBlepOscillator for every waveform, Svf, Biquad, OnePole, DcBlocker, DelayLine, LinkedCompressor with its own key and with an external key, key high-pass and lookahead, LookaheadLimiter in SamplePeak and TruePeak modes; in `dsp_unit_conformance_more_test.cpp`, ExpSmoother and LinearRamp per tick and per sample, Adsr, AdsrLanes in the scalar edition and in the baseline and AVX2 kernels, OscillatorLanes into SvfLanes for every waveform on both kernels, WhiteNoise, HalfBandUpsampler and HalfBandDownsampler at 31 and 127 taps, PeakWindow in both modes and precisions, and LevelDetector; see `dsp_unit_conformance.hpp`); `graph` (ctest `keel_graph_node_conformance`: the node template for every built-in kind and for oversample groups around `shape` and `delay`; see `node_conformance.hpp`) | every configuration; the allocation checks are meaningful in Guarded only, the effect analysis on clang-cl |
| CLI tests | `tools/keel/tests/test_cli.py` (Python `unittest`, ctest `keel_cli_tests`): the Markdown renderer, the embed generator, the scaffolder (both kinds, with and without an editor, inside the tree and as an external project whose targets are the in-tree project's text, no leftover placeholders, refusals), the profile report, the documentation site, and `params`, `profile` and `trace` on the built-in models when `keel-render` is built; `keel package --installer` on Keel Reference Chain, installed and uninstalled under a test root and signed with a throwaway certificate when signtool and OpenSSL are present, and `keel sign --verify` refusing an untrusted root unless told, another signer, an altered file and an unsigned one | every configuration; the built-tool cases skip when the tool is missing |
| Installer tests | `tools/installer/tests/installer_test.cpp` (ctest `keel_installer_tests`): the payload format and its reader against damage, the trailer in front of a certificate table, SHA-256 and LZMS, the uninstall entry in a private registry hive, the install record's strictness, the engine installing, upgrading, refusing a downgrade, cancelling and retrying a held file with everything rolled back, refusing damaged data, changing components and uninstalling under a test root, and `keel-pack` with the Setup program and its uninstaller end to end (docs/INSTALLER.md §9) | every Windows configuration |
| Audio file tests | `keel/audiofile/tests/audiofile_test.cpp`: WAVE at every depth it reads (PCM 8/16/24/32, float 32/64, the extensible header and RF64), AIFF and AIFF-C in both byte orders and at three depths with the 80-bit extended rate, a FLAC stream of one verbatim frame with both checksums, what the limits refuse before anything is allocated, what malformed and truncated files do, every prefix of a good file, and reading from disk. Every file is built byte by byte in the test, so the suite carries no binary fixtures; it also decodes the fuzzer's three seeds, so a seed that stopped parsing cannot rot. `keel/render/tests/wav_test.cpp` covers the same reader through the offline tooling's writer | every configuration |
| Undo tests | `keel/processor/tests/history_test.cpp` (a gesture collapsed into one step, the host's automation and a preset's own values left alone, a bracket recording one step and an abandoned one recording none, the limit and the future thrown away, the host told what was undone), `keel/ui/bind/tests/history_bar_test.cpp` (the bar following the history, a knob dragged with the pointer becoming one step, the keyboard reaching the history wherever the focus is, the text area keeping its own Ctrl+Z) | every configuration |
| Preset tests | `keel/presets/tests/presets_test.cpp` (factory and user entries, navigation, save-as, rename and reload through an instance, the envelope and bare-tree decoders, safe and unique file names, tags as categories with `matches` and `categories()`, `retag` in place with the state kept), `keel/ui/bind/tests/preset_bar_test.cpp` (the bar's buttons, the modified marker, saving), `keel/ui/bind/tests/preset_browser_test.cpp` (the browser: rows, load, save as, rename, retag, delete, closing, the search and category filters, a tooltip on every control found by walking its tree and shown where the pointer rests, and two pictures left in the working directory), the CLAP adapter's `clap.preset-load` case | every configuration |
| Modulation editor tests | `keel/mod/tests/mod_test.cpp` (the surface's rows, edits and commit hook; the MSEG edits: points between their neighbours, insertion, removal with the markers following, the markers validated, the public shape and level), `keel/ui/bind/tests/matrix_panel_test.cpp` (the panel's lists and edits; Edit MSEG opening the sheet), `keel/ui/bind/tests/mseg_editor_test.cpp` (the graph's drags, bends, double clicks and keys with one commit per completed edit; the editor's markers and release mode), `keel/ui/widgets/tests/widgets_test.cpp` (the sheet) | every configuration |
| Layering check | `keel_check_layering` runs `scripts/check_layering.py` against the module manifest the build writes; since 2026-10-06 it also fails a raw `__FILE__` in a module's or a format adapter's sources, a machine path in every shipped build (docs/SDK.md) | every configuration |
| Function-effects canary | `keel_function_effects_canary` (`tests/function_effects/canary.cpp`, registered in `tests/CMakeLists.txt`) checks that the static realtime layer (docs/REALTIME_SAFETY.md L2) still fires. clang-cl compiles the fixture syntax-only (`/Zs`) with `-Xclang -verify -Xclang -verify-ignore-unexpected=note`, so the test passes only when every row's `expected-error` is reported on its line and nothing else is. The rows: an opaque direct call; an override without `KEEL_RT` of a `KEEL_RT` base; a call through an unannotated virtual; a conversion that adds the attribute; a call through a plain pointer; `std::function`'s call and destructor (matched by substring, because the callee named is the standard library's internal type); implicit destructors at scope end and of a temporary; a `static constexpr` local; `thread_local`, global and local; a definition carrying `KEEL_RT` without `noexcept` (`-Wperf-constraint-implies-noexcept`, RS-7). Two rows must stay silent: a deduced annotated callable, and a `KEEL_RT_UNSAFE_BEGIN/END` region. The fixture uses `KEEL_RT` and the region macros, never the raw attribute. Its flags come from a target that received `keel_target_defaults` (`keel_function_effects_canary_flags`, excluded from the default build), plus the project's and the configuration's flags and the C++20 option, which CMake does not put in `COMPILE_OPTIONS`. Each of these fails it, measured on 2026-09-24: the line in `cmake/keel_options.cmake`'s clang-cl branch that adds both flags deleted (all 14 rows "expected but not seen"; before the `noexcept` row existed, deleting `-Wfunction-effects` gave the 13 function-effects rows), `KEEL_RT` defined empty in `platform.hpp` (the same 14), an unsafe call added to an accepted row ("seen but not expected"), and `-Wperf-constraint-implies-noexcept` alone removed from that line (the `noexcept` row "expected but not seen"). It cannot see `KEEL_HAS_FUNCTION_EFFECTS` turning OFF on clang-cl: the flags and the test's registration both require that option, so they go together. Its command is fixed at configure time, so run it after a build or a reconfigure: a tree configured before a flag change runs the old flags. The expected texts are clang-cl 22.1.8's wording. A Clang release that rewords one fails the test, and the text is then updated | clang-cl 22 or later with `KEEL_WARNINGS_AS_ERRORS`, every configuration, including the AddressSanitizer and fuzz presets (run with them, `noexcept` row included, on 2026-09-24). Not registered on MSVC, on the GNU-driver Clang (Linux, macOS) or on clang-cl 20 and 21: Clang 20 words some rows differently, and NOT VERIFIED there, because no Clang 20 has run it |
| Documents check | `keel_check_docs` runs `scripts/check_docs.py` (five rules: a "not yet" clause naming a shipped milestone or an implemented format interface; every ADR linked from its index; a commit hash cited by a framework document belongs to some branch, since a rebase leaves the old hash resolving with no symptom; and no control character in a current-state document - below 0x20 other than tab and newline, DEL, or the C1 range 0x80-0x9f - which a backslash collapsing through a shell or a Python octal escape leaves, and which a line-based check cannot see) and `keel_check_docs_selftest` runs its self-test, which rewrites a commit in a scratch repository and expects the old hash to be named. A product session checks its own documents with `--files` | every configuration |
| SDK install audit | `keel_check_install` installs the leg's configuration to a scratch prefix with a space in its path and runs `scripts/sdk_audit.py install` on it: no installed text file names the source tree, the build tree or the prefix; every include in every installed header resolves inside the SDK; no vendored library's header reaches a public interface, and the plug-in ABIs only from the format adapters' headers; every licence text the notices point at is installed (docs/SDK.md §7) | every configuration |
| SDK leg | `scripts/sdk_smoke.py` (docs/SDK.md §7): the `win-msvc-sdk` preset in Release and Guarded, every public header compiled on its own, both configurations installed into a prefix outside the tree and audited, an effect and an instrument scaffolded by the *installed* CLI and built and tested through `find_package(Keel)` alone in both configurations, their bundles and apps searched for machine paths in ASCII and UTF-16, the app run with `--help`, the VST3 validator and clap-validator on the Release bundles, and each product's Setup program built by the installed CLI, installed under a test root and uninstalled | its own leg; the `windows-sdk` CI job |
| SDK upgrade exercise | `scripts/sdk_upgrade.py` (docs/SDK.md §7): this checkout installed as version A, a copy with the version header bumped to the next minor installed as B, an external product scaffolded by A's installed CLI and built against A; unchanged, it is refused by B with a message naming both versions, and refused with clang-cl against A with a message naming both compilers; with its one pinned line changed it builds against B, and its parameters, controller pages, plug-in identity and render are compared with A's | by hand, Release, MSVC; it builds two SDKs, so it is not a leg |
| Benchmarks | see [BENCHMARKS.md](BENCHMARKS.md) | Release for timing, Guarded for allocation counts |
| Offline renders | `keel-render --scenario <json> --out <wav>` (tools/render) renders any registered model under a block plan with scripted events, automation and transport, counting realtime violations and the allocations of the thread that calls `process()` (since 2026-10-06 not a worker thread's of the model's); `render::compareWithGolden` records or compares golden WAVs with a tolerance policy, and refuses to record one from a render that holds a sample which is not a number, because a WAV stores 0 for those (docs/AUDIO_FILES.md §8) and such a golden could never be matched again; a comparison also counts those samples and names the first, so an infinite error carries its cause | any configuration; violation and allocation counts need Guarded |

## Running

```bash
ctest --preset win-msvc-guarded          # or any test preset in CMakePresets.json
ctest --test-dir <build-tree> -C Guarded # equivalent, on an existing tree
<build-tree>/Guarded/keel_rt_tests.exe --filter spsc --quiet
```

Test executables accept `--filter <substring>`, `--list` and `--quiet`. A run in which no test ran - a
filter no name contains, an executable no test was compiled into - exits 2 and says why (2026-11-11): nothing
ran is not a pass, whether a gate or a planted fault is the one reading the exit code.

## Writing tests

New tests use the in-house harness (`keel/testing`, docs/adr/0016). Suites ported from Substrate (ADR-0017) keep their Catch2 form so that the port is reviewable line by line; new cases added to a ported suite may use Catch2 as well. Catch2 executables are the only Keel targets compiled with exceptions and RTTI; the libraries they link are not.

```cpp
#include <keel/testing/test.hpp>
#include <keel/testing/realtime_check.hpp>

KEEL_TEST(spsc_queue_round_trip) {
    const NonRealtime nrt;
    SpscQueue<int> queue(nrt, 8);
    KEEL_CHECK(queue.push(1));
    int out = 0;
    KEEL_REQUIRE(queue.pop(out));      // returns from the test on failure
    KEEL_CHECK_EQ(out, 1);
    KEEL_CHECK_NEAR(0.1f + 0.2f, 0.3f, 1e-6f);
    KEEL_CHECK_REALTIME_SAFE("push/pop", [&]() noexcept { (void)queue.push(2); (void)queue.pop(out); });
}
```

Rules:

- `KEEL_CHECK_REALTIME_SAFE` registers the test thread as realtime and fails when the RT guard reports a violation. Allocation detection needs the Guarded configuration; lock and file-I/O wrappers report in Debug and Guarded. Do not fail checks *inside* the callable (reporting formats text); assert on results afterwards.
- Tests that need the realtime registry directly use `rt::RealtimeScope` or `base::rtreg::registerCurrentThread`; anything that allocates inside such a scope is a violation, which is the point.
- Catch2 suites use `keel::testing::RealtimeProbe` (registers the thread, counts guard reports silently; `violations()`, `reset()`) in place of Substrate's `RealtimeScope`, and skip with `SKIP(...)` when `base::guard::isCompiledIn()` is false. `base::guard::allocationBytes()` (cumulative bytes requested) replaces Substrate's live-byte measurement in footprint tests.
- Precondition failures (`KEEL_EXPECT`) call the assert handler; tests that exercise them install a recording handler (see `rt_registry_test.cpp`) and rely on the bounded continuation path of the checked function.
- Per-target SIMD tests use `KEEL_TEST_EXPANDED(KEEL_SIMD_TARGET_SUFFIX(name))` so that each unit registers distinct names, and every function that touches vectors carries `KEEL_SIMD_ATTR`.
- Tests compare kernels against plain scalar references with explicit tolerances; bit-exactness is asserted only where the operation is exact (integer data, copies, interleaving).
- **A DSP test that takes a sample rate runs at 44.1, 48 and 96 kHz, and states what it checks in hertz or seconds** (since 2026-10-06). The DSP library's mutation run OR-009 planted rates fixed at 48 kHz in keel/dsp: six of nine survived, three of them because every call compiled into the suites passed 48 kHz and the compiler folded the mutant into the original. A unit's time or frequency checked at one rate only is not checked.
  - **The expected value is the test's own** (since 2026-10-07, after OR-010): worked out from a definition or a public constant - an RBJ design's response at its f0, a one-pole's 1/sqrt 2 at its corner, the 99 % convention, round(seconds x rate) - or the same unit at 48 kHz within the rounding a rate forces on it (a prime length, a whole tick). Never read back from the unit's own observers: the reverb's three-rate arrival test took its expectation from `lineLengthTarget()` and `outputTapOffset()`, so it agreed with any length the reverb gave itself.
  - **A clamp to a fraction of the rate is checked where it engages**: asked above it, a unit must behave as when asked exactly at it. A corner far below the limit never reaches the clamp, which is how a DC blocker's limit fixed at 48 kHz survived the first pass.
  - **A tolerance says where it comes from, and is held against what a rate fixed at 48 kHz does**: 8.8 % at 44.1 kHz, half or double at 96 kHz. Rounding to whole ticks or primes and single precision over a long approach are the usual sources: a float one-pole coefficient of N ticks rounds by up to 2^-25, which alone moves its 99 % point by N 2^-25 / ln 100 of the time - 0.019 % at 0.3 s per sample at 96 kHz.
  - **Evidence** (2026-10-07): each of the 65 places keel/dsp reads a rate, fixed at 48 kHz one at a time, fails keel_dsp_tests. The first pass caught 63; the DC blocker's clamp and the reverb's length glide survived and now fail checks written for them, as does the reverb's damping prewarp, which only a stability test at 8 kHz had caught. The checks live in `smoother_test.cpp`, `envelope_rate_test.cpp`, `filters_cross_rate_test.cpp`, `rate_helpers_test.cpp`, `dc_blocker_test.cpp` and the dynamics and reverb suites. Every site, the text its fault replaced and the cases that failed are in docs/reviews/2026-10-07-cross-rate-faults.md, so the run can be repeated. The DSP library replicated it independently the same day (OR-011): OR-009's own enumeration of 73 sites, made before this one, through OR-009's harness, and all 73 were killed.
  - **A test that compares across rates says when a quantity is not rate-invariant.** Abel and Huang's echo density counts samples, so the same echoes per second read half as dense at 96 kHz. The reverb's test holds the bound in milliseconds at each rate and compares nothing across them.
- **A ramped value is read per frame while it moves.** A setting that glides at the control ticks and ramps per sample between them is checked for a 32-frame staircase by reading it, or what it drives, every frame (OR-009's property P4: a ramp held for 31 frames passed every click detector).

## Conformance templates

RS-9 asks every `processor::Model`, `dsp` unit and graph node kind for an instantiation of its template.

**A processor model.** Call `runProcessorConformance(ctx, nrt, factory, script)`. The script holds:
- `automation`: points of {frame, parameter index, plain value}, delivered in the block that holds their frame, or with a zero-frame call at their frame when the plan makes one there: a zero-frame call is a host's flush, as a VST3 host's zero-sample process is, and the block after it carries the rest (since 2026-10-06, backlog row 116);
- `bypassToggles`, delivered as the automation is;
- `events`: `noteOn(frame, key, velocity, id)`, `noteOff(...)` or any event, delivered in the block that holds its frame and never with a zero-frame call;
- `editState`: for state beyond the parameters;
- `total`, `start` and `maxFrames`;
- `liveness`: what "this model still does the thing it is for" means for it, below.

A script plays what the model's header documents that it reads, and says why the rest is left out. Every instantiation runs the checks listed in RS-9 and prints one line per model, with each output bus's non-zero samples. Block-partition independence (check 3) also renders the script with a zero-frame call at every frame it automates, carrying that frame's points: their values must hold from the next block exactly as when a block carries them, and the line counts the points zero-frame calls delivered. A model that declares an optional input bus - a sidechain - is checked twice more (ADR-0049): it renders with that bus deactivated while the host keeps feeding it, block-partition independently, and after two blocks of NaN and infinity on it, a reset must bring it back to what a fresh instance renders. `processor::testing::SidechainModel` is the probe the framework instantiates for those checks, and `Host::setBusActive` is how a test deactivates a bus. Every model is also rendered by a host that processes in place, which must match separate buffers bit for bit (`Host::setInPlace` makes a test host share an output bus's buffer with the input it is paired with, and `Host::setInputConstantMask` passes a host's constant-channel hint). The summary line says how many output buses were shared, or that none could be. Every model is also rendered with every automatable control moving at once (check 9, `Script::movingControls`), under the standard block plans, at the script's rate and at twice it: a control read once per block shows as plans that disagree, and the line names the control that shows it alone. It is report-only until a model sets `movingControls.gate`, as the framework's own models do, so that it landed without reddening a product's tests; `movingControls.finding` sets a measured defect aside the way liveness's does. A step on a fixed grid is the same under every plan, so check 9 has a CLICK PART, off unless a model sets `movingControls.clicks.run` (it renders each control six times for half a second): an effect's inputs carry declared partials in place of conformance noise, an instrument holds a note, and each control moves alone - a continuous one ramped out and back against five renders that hold it, judged by the measurement kit's level gate; a discrete one cycled through its values at least six times at scattered phases, each switch judged by the switch measure and the control by its worst. A smoothed control must pass; an unsmoothed one and a switch are reported, a switch failed only where the script lists it in `clicks.clickFree`, which needs a per-sample crossfade. Report-only until the model sets `clicks.gate`. A test set aside on a recorded finding skips unless `KEEL_TEST_FINDINGS=1` is set, and it says what the finding is.

**Liveness, and why it is a relation rather than a property (2026-09-20).** The template used to ask liveness of one
render — the reference must hold non-zero samples before bypass — which a model 200 dB down satisfies. EARTHQUAKE
shipped a drive whose top fifth made the instrument 25.3 dB quieter than the same material undriven in the band it
acts on — their EXP-006: one C1 note at A4 = 440, the band above 200 Hz, that control at 100 % — worsening as the
control rose, while staying plainly audible; every gate passed. So a model now declares
`Script::liveness`: the band it acts in, the control its strength rides on, and the values to sweep that control
through. Each value is rendered with that control's own automation and every bypass toggle removed, so that what
differs between two renders is the control and nothing else, and the level is taken from the tail of each render, by
Hann-windowed DFT bins inside the band (`tests/conformance/common/band_level.hpp`, self-contained so that no product's
conformance test gains a link dependency for it). Two things are then asked:

- **the level may not FALL as the control rises**, by more than `maxFallDb` (1 dB by default). This is the check with
  teeth and the reason it goes first: it tests a shape — more of the control may not mean less of the effect — which
  is far harder to tune into passing than any single threshold. On EARTHQUAKE's published sweep (62.7, 63.1, 39.7,
  33.3, 22.4 dB) it fires at the second step, on a 23.4 dB fall;
- **the level must RISE across the sweep**, by at least `minRiseDb` (0.5 dB by default). A sweep that changes nothing
  tests nothing, and it does so by passing: EARTHQUAKE's GRIND growl arrives about a quarter of a second after the
  note, so a 2048-frame script — 43 ms — would have compared five renders of the same audio and passed on all of
  them. The failure prints every swept value with its level, because which of them are equal tells the three causes
  apart: all nearly equal is a window that closed before the character arrived, all equal *and* equal to bypass is a
  band that holds the part the control does not move (a level-compensated saturator, whose answer is to declare the
  band where the added content lands), all exactly equal is a control that does nothing;
- **with the control at the top of its sweep, the level may not sit further below the same script bypassed** than
  `belowBypassDb` allows. Undeclared by default and skipped when it is, because a limiter, a gate and a reverb's
  wet-only output all legitimately sit below bypass: a number here is a claim about that model, not a framework
  constant. A model with no input bus has nothing to be bypassed to, and the summary says NOT APPLICABLE rather than
  passing on silence.

`sweepPlain` is named for its units: the values are plain, the same as the script's automation, not normalized —
EARTHQUAKE would have guessed normalized from the old name, and a percentage parameter accepts both ranges without
complaining. `liveness.total` gives the swept renders a length of their own: a model whose character arrives slowly
needs its window to sit after the onset, and lengthening the script's own `total` for that would make the other five
checks render the same length for a window they never look at. It moves the window later rather than making it
longer — the window is the last 4096 frames at most, a cap that keeps the Goertzel affordable (the work is bins × N,
so 48 kHz over 200 Hz–24 kHz costs 8 million multiply-adds at N = 4096 and 530 million at N = 32768), so the
resolution is 11.7 Hz at 48 kHz whatever the render length, and a declared 200 Hz edge lands at 211 Hz. A model
needing a sharper edge than that wants a different measure — a time-domain band-pass, O(N) for any window with soft
edges instead of quantised ones — and the header says so.

The sweep is ordered by **increasing effect, not by increasing plain value**. For most controls those agree. For an
inverse one they do not, and the plain values are written largest first: `earthquake.violence.protect` is the
frequency below which the sound stays clean, so raising it makes the effect smaller, and so do a high-pass cutoff, a
Damping, a Clean and a Dry — declared the other way round, the fall check fires on a model that is working perfectly.
A sweep that changes direction in plain value is refused as an author error. Put the **ends** of the control's real
range on the list rather than a spread across it: a defect living in the last tenth of a knob is invisible to a sweep
that stops short of it, and what that sweep shows instead is a clean monotone rise — a pass, and a convincing one.
EARTHQUAKE's is caught by 0/25/50/75/100 only because 100 is on the list. The band and the script are chosen
together, since a band above the fundamental is not a fixed frequency: EARTHQUAKE's 200 Hz is right for their case at
C1 and wrong an octave up.

A model that declares neither a sweep nor a `reasonOff` prints **UNGATED**, and nothing is recorded as having passed:
no check ran, so no check passed. Every model the framework itself instantiates now declares one or the other —
`SidechainModel`'s reason is the instructive one, since its only control is a ducking amount, so more of it means
less output by design.

A model that has *measured* a defect its own sweep fails on declares `liveness.finding` rather than widening a
tolerance until the gate agrees: the sweep still runs, every level is still printed, the failures are set aside under
the finding's name, and `KEEL_TEST_FINDINGS=1` turns them back into real failures for anyone working on it. **A
finding that stops failing fails the run**, because a set-aside that cannot notice its own repair is the thing this
whole check exists against; the message says the *declared sweep* no longer reproduces it, which for a sharp-edged
defect is much weaker than "fixed". EARTHQUAKE exercised all three branches on their own engine — set aside, forced
back on, and switched to a character whose sweep rises, which failed with NO LONGER REPRODUCED — and within a minute
of declaring it found that the headline figure in their research log had been measured at a tuning reference the
method block did not list. Put the conditions in the finding's text, not just the number.

**A DSP unit.** Write a fixture, a default-constructible class that adapts the unit, and call the template with the checks the unit's header or documentation promises:

```cpp
#include "dsp_unit_conformance.hpp"   // tests/conformance/dsp/

class ClipperFixture {
public:
    using Sample = float;
    static constexpr std::uint32_t kInputs = 2;   // 0 for a generator
    static constexpr std::uint32_t kOutputs = 2;  // 0 for a meter, which observes instead
    static constexpr const char* kName = "AdaaClipper<float>";
    base::Status prepare(const base::NonRealtime&, std::uint32_t maxFrames);  // Control
    void reset() noexcept;
    void process(const Sample* const* inputs, Sample* const* outputs, std::uint32_t frames) noexcept;
    static Sample input(std::uint32_t channel, std::uint64_t frame) noexcept;  // deterministic
    // A unit whose result is a reading adds kObservations and
    // void observe(std::span<double> values) const noexcept;
};

KEEL_TEST(conformance_dsp_adaa_clipper_conforms) {
    const DspClaims claims{.inPlace = true, .finiteDuringNonFinite = true, .resetRecoversFromNonFinite = true};
    conformance::runDspUnitConformance<ClipperFixture>(ctx, claims, DspRun{.maxFrames = 256, .totalFrames = 4096});
}
```

The fixture holds everything the unit's contract asks of a caller: settings applied at fixed frames counted from `reset()` (split the call there), a counter it resets, a queue for a unit that delivers late, the split of its inputs into audio and an external key (the compressor's keyed fixture takes four inputs; in place, only the inputs that have an output of the same index share its buffer). A premise the checks rely on, such as a limiter actually driven into its ceiling or a key that actually causes the reduction, is measured and checked in the test before the template runs. `DspClaims` holds only what the unit documents: `inPlace`, `finiteDuringNonFinite`, `finiteAfterNonFinite` with `nonFiniteSettleFrames` (derive the bound from the contract and say how in a comment), `resetRecoversFromNonFinite`. Every instantiation runs realtime safety, nine block plans, reset determinism and zero-frame calls. Each check prints what failed, with the block plan and the first differing sample in hexadecimal; each unit prints one line of what ran and what the reference render held, so a silent unit or a reading that never moves is visible.

**Check 7 here too, and for the same reason** (2026-09-20). `nonZeroOutputs > 0` was this template's liveness and it
could only fail against silence — so a unit that has stopped doing its job while still passing its input through
sails past it, which is not a hypothetical: it is the shape of the defect that reached a shipped product. A fixture
that can be swept adds `static constexpr double kSampleRate` and `void setSweptControl(double)` (`SweptDspFixture`,
a refinement of `DspFixture` in the way `ObservingDspFixture` already is), and the call passes a `DspLiveness`:
the band, the values to sweep through, `maxFallDb`, `minRiseDb`, and optionally `belowInputDb`. The three
differences from the processor's edition all come from a unit being smaller than a model — there is no bypass
parameter, so the floor is measured against **the unit's own input** in the same band; the fixture owns the control
rather than a parameter id; and the sample rate comes from the fixture, because nothing else here knows one.
`setSweptControl` is a Control-side call on a freshly prepared fixture, never during a render, so it may do whatever
`prepare` may do. A unit that declares neither a sweep nor a `reasonOff` prints **UNGATED**, which today is most of
them and is meant to be uncomfortable.

**Check 7's sweep is static, in both templates.** Every point sets the control and renders a settled unit, so what
is measured is the steady-state response. A unit that is right at every settled value and wrong *while the control
moves* — a coefficient update that clicks, a smoother that overshoots, a recompute that drops a sample — passes it,
and "liveness: swept …" in a summary must not be read as covering it. Raised by EARTHQUAKE before the check landed
rather than after.

**Check 8 moves the control, in the DSP-unit template** (2026-09-23). A fixture that also has
`void moveControl(double) noexcept` — a *realtime* call, made between two `process()` calls, that does to the unit
what automation would and resets nothing — is a `MovingDspFixture`, and `DspLiveness::motion` (a `DspMotion`)
declares how it moves: the control jumps between the two ends of the sweep eight times inside one render,
`jumpSpacingFrames` apart. The spacing is declared by the unit, because a unit has no parameter `Spec` to read a
smoothing time from; a fixture that can move but declares none is refused. From the first jump on, no 256-frame
window of that render may **peak** more than `peakAllowanceDb` above the largest peak *any* settled render reaches
in the same window — the settled renders are the reference, so nothing about what the unit should output has to be
known. The moving render runs under the realtime guard, and `finding` has check 7's semantics. A swept unit whose
fixture cannot move prints `motion: UNGATED`; a unit with no sweep prints nothing for it. The 6 dB default comes from
both sides, all printed by the suite: Keel's Svf reads +0.0 and +1.0 dB on its two fixtures and the `FdnReverb`'s
decay +0.9, while a canonical direct form II lowpass that is exact at every settled corner reads +32.7 to +43.4 dB
on its failing upward jumps, and Keel's own Biquad +32.2 to +39.8 dB on every downward one. That last is declared as
a finding on the Biquad's corner fixture, and it is why `filters.hpp` now sends a corner that moves in steps to the
Svf. Every summary prints the worst window of each jump, because the direction decides which form fails and where a
jump lands in the signal decides how much: the direct form's first upward jump reads +0.0 dB.

**What check 8 does not reach**, because it is a peak relation against the loudest settled render and sees only a
moving render that is too loud. A recompute that drops or zeroes a sample during a slow glide is never louder than
anything; catching it needs a sample-step relation whose threshold comes from the settled renders at the values the
glide is passing. A settling slip — a unit that ends up a frame late, or never quite returns to the settled render of
the value it was sent to — has the right peaks; catching it needs the moving render compared with that settled
render after the move, against a floor measured from the unit itself. Both stay on `docs/CAPABILITY_BACKLOG.md`, as
does an overshoot smaller than the allowance (a gain control declares its own, far below 6 dB), and the processor
template, whose sweep is still static only.

**Fault injection stays in the suite.** `tests/conformance/dsp/dsp_liveness_test.cpp` is the pattern: a demonstrator
with a compile-time `Defect` — none, stops shaping while staying loud, a control that does nothing, and one that
sits below its own input — run against `keel::testing::Context{Context::kSilent}`, a context that counts failures
without printing them, so a test can assert that a check **fails** without a green run printing "check failed". The
defect that matters is the one that stays loud: the test asserts it passes checks 1 to 6 and `nonZeroOutputs > 0`
before failing check 7, which is the whole argument for the check in one place. And each injection is matched
against `Context::caught()` — the text of the check that fired — because a test that asserts only "something failed"
passes when the wrong check fires: break the floor, watch the rise check fail for an unrelated reason, and the test
goes green on a defect it never detected. Check 8 is proved in the same file the same way: the direct form II
lowpass is asserted to pass checks 1 to 7 with exactly the Svf's settled levels, and then to fail check 8 on upward
jumps and never on a downward one, matched against the text of the jump that failed.

**A graph node kind.** Describe the kind and the patch around it:

```cpp
#include "node_conformance.hpp"       // tests/conformance/graph/

KEEL_TEST(conformance_graph_delay_node_conforms) {
    NodeUnderTest node;
    node.kind = "delay";              // registered by registerBuiltinNodes or node.registerKinds
    node.label = "delay";
    node.config = &delayConfig;       // NodeConfig for chain `copy`, stage `stage`
    node.stages = 2;                  // nodes in series per chain (one input, one output)
    node.oversample = 0;              // 2 or 4 puts each chain in a group of its own
    conformance::runNodeConformance(ctx, node);
}
```

The template wires one graph input per input port, `copies` parallel chains and one graph output per chain output, runs it through `graph::Runtime` with a worker pool where the check needs one, and prints the compiled plan's summary line. `laneParameter` binds a configuration parameter to a per-frame lane from the absolute position (not inside groups, whose lanes are block-constant by declaration); `stateContinuity = false` is for a kind whose state is documented not to survive a swap.

**Proving a check.** A check that cannot fail proves nothing. When a template changes, break one instantiated unit or node on purpose (a single-frame block rendered differently, a reset that forgets, an allocation in `process`, a zero-frame call that writes), watch the check fail with a precise message, and revert. The templates were proven this way when they were written (2026-09-16), and so were the processor template's new checks the same day.

## Measurement kit

`keel/testing/measure/` holds the instruments a DSP test measures with (the DSP roadmap's E1, 2026-10-06). They are
header-only, double precision and self-contained, so any test can use them without a link dependency, and they
share no code with what they measure. The DSP library's OR-001 found that a reference sharing the unit's own code
makes a gate true by construction, and products are measured through `keel::dsp`'s FFT, so the kit has its own.
The DSP library's numpy scripts are the instruments' oracles.

| Header | Instrument | Oracle |
|---|---|---|
| `fft.hpp`, `windows.hpp` | a radix-2 FFT and power spectrum; symmetric Hann and four-term Blackman-Harris windows | the direct DFT, Parseval |
| `harmonics.hpp` | a coherent render's harmonics: the fundamental's level, THD, the power off the harmonic bins (alias and noise) and the loudest bin there. On an odd bin of a power-of-two N an aliased harmonic cannot land on a true one | `lab/dl007/alias_table.py`; Keel's own oscillator test |
| `null.hpp` | the counterfactual null (OR-001's D4): a render against a twin, aligned by an integer delay and a windowed-sinc fraction; the residual's peak and RMS over an event region; the twin gap | `lab/or001/or001_detect.py` (`d4_stat`) |
| `sidebands.hpp` | the declared-partial sideband meter (OR-001's D2): images at k·fs/P around the partials a fixture declares, per 10 ms Blackman-Harris window; `calibratedThresholdDb` | `lab/or001/or001_detect.py` (`d2_setup`, `d2_stat`) |
| `aliasmap.hpp` | the swept alias map: each tone of a sweep rendered at the base rate and at 8 times it, and the power off the harmonic bins compared in the base band - what the base rate adds beyond the reference is its aliasing, measured at every tone | a naive hard clip against a plain gain |
| `crossrate.hpp` | the cross-rate mode: renders at 44.1, 48, 96 and 192 kHz resampled by the DFT (Bluestein for any length) to one rate, and their third-octave levels compared. A constant fixed in samples where it was meant in time shows only here | the direct DFT; a sine resampled against the sine computed at the new rate |
| `levelgate.hpp` | DL-009's level gate for periodic artefacts (the roadmap's E2): per window, each declared partial's images at \|c - f\| and c + f, c = k·fs/P, judged by S (the artefact against the partial that made it), M (against what the render holds in that band anyway) and its level in dBFS; fails at S ≥ -60 dB, M ≥ -20 dB and -100 dBFS or more. The artefact is estimated against floor renders that hold the control still: the signal difference where they agree (unmoving material), the power excess where they do not. `exclusiveBands` names the period a staircase is on | `lab/dl009/dl009_measure.py`, adapted; a second implementation in numpy, equal to 0.1 dB on every case |
| `switchclick.hpp` | a one-off switch's click: the energy far from the declared partials at the switch, in excess of the same away from it, judged by C (against the carrier), M (against the render's own far content) and A (against how much changed: its abruptness), A's threshold calibrated at run time on clean switches; `stepped` names a crossfade moved once per tick | the same numpy implementation |
| `stepped_sine.hpp` | stepped-sine magnitude and phase against an analytic transfer function (KR-04, 2026-12-10): log-spaced points from 20 Hz to min(20 kHz, 0.4 fs), each moved onto a whole number of cycles of the analysis window so the projection is exact; per-point dB and degree error with a declared latency removed; points whose expected gain is below a floor are reported, not judged, and a run with nothing judged or a non-finite point fails | a digital one-pole against its own z-domain response (2e-13 dB); the analogue RC it was designed from (2.4 dB off at 19.2 kHz) |
| `reference_compare.hpp` | comparison with a high-rate reference (KR-04): unit and reference through one declared Kaiser lowpass designed in Hz, the reference read every R-th sample, worst and RMS error over the fundamental's amplitude; the reference recomputed at 2R must move by less than a tenth of each tolerance, else the result is inconclusive, and a missing refinement is inconclusive too. The verdict uses the distance between the two references, which bounds the change in either result | a known 1e-3 error read as 1.00006e-3 worst and 7.0711e-4 RMS; a reference whose error halves with its step |
| `recovery.hpp` | recovery after overload (KR-04): from the burst's end to the frame from which the overloaded render stays within a band of the linear render until the end, held for at least a stated time; a relapse moves recovery past it | an exponential decay, recovery exact to the frame (2211 frames for tau 480 into a 1 % band) |
| `solver_health.hpp` | solver-health assertions (KR-04): a plain `SolverStats` a unit fills per solve (iterations, failures, final residual over its convergence threshold; a NaN residual stays the worst) judged against `SolverHealthLimits`, each limit reported on its own | counts known by construction |
| `band_level.hpp` | the liveness checks' band level, lifted unchanged from `tests/conformance/common`, which forwards to it | itself, before the lift |
| `block_plans.hpp` | the standard block plans, the deterministic conformance signal and noise, and bitwise comparison, lifted unchanged from `tests/conformance/common`, which forwards to it; their hash is a copy of `keel::dsp::mix64`, since the kit depends on `keel/base` alone | `keel::dsp::mix64`, bit for bit over a million values, and the seeded sizes and noise as computed before the lift |

**How they are used, from OR-001 and the DSP library's C4 redesign note (2026-10-06).**
- **Never score a step against the render's own steepest step.** That detector, as the roadmap first wrote it,
  fired on every kick steal and every vibrato. Use the null where an independent twin exists, and the sideband
  meter on tonal material.
- **The null is only as good as its twin.** A twin shares the unit's semantics but not its code. Its gap,
  max |correct - twin|, is the limit of detection, and a gate's threshold is twice it. A twin that is the render
  itself passes anything.
- **The sideband meter needs its partials declared** from the control values that made them, never found from
  spectral peaks. On noise it has nothing to measure, and it says so.
- **Calibrate every threshold on seeds disjoint from the scoring seeds.** Report the limit of detection per cell,
  and name the reading of every "worst case".
- **Static defects** (a fixed-sample delay, a half-sample delay) need a reference: the null, or a cross-rate
  comparison.

`keel/testing/tests/measure_test.cpp` checks each instrument against values known by construction, each with a
fault it must catch, and `clicks_test.cpp` does the same for the level gate and the switch measure.
`validation_measure_test.cpp` does it for the four KR-04 instruments, which the Electrical Abstractions work asked
for so a circuit model - or any unit - can carry its validation protocol in Keel's normal test run; ten faults
planted in the instruments (2026-12-10: the declared delay ignored, a pass with nothing judged, a non-finite point
let through, the reference not lowpassed, a missing refinement counted as conclusive, the refinement threshold at
the whole tolerance, recovery at the first in-band frame, the hold ignored, a NaN residual forgotten, failures not
counted) were each caught. How a unit counts Newton iterations, what it calls a failure and how it scales its
residual are the unit's to document; the kit fixes only the shape.
`keel/dsp/tests/measure_reference_test.cpp` reproduces the roadmap's recorded numbers on Keel's own units: the
polyBLEP saw's worst alias at 8004 Hz, -23.6 dB (the naive saw -9.5 dB), and the ADAA clip's droop, -1.25 dB at
8 kHz and -11.7 dB at 20 kHz, |cos(pi f / fs)|.

**What the click instruments learned before they landed (2026-10-06).**
- **A residual built from fits on each side of a switch is blind to it.** Fitting the declared partials before and
  after and subtracting each side's fit from its own side rebuilds the instant step: that residual read 0.0 dB on
  every instant switch and +93 to +97 dB on clean 1 to 5 ms fades. The switch measure reads the far energy instead.
- **Subtract signals where the material does not move, powers where it does.** Material the control does not touch
  adds a cross term to a power excess: an artefact 60 dB under its partial, under material 30 dB under it, reads
  18 dB high - or cancels. Material that moves with the control (a saturator's harmonics) leaves its legitimate change
  in a signal difference. The level gate asks the floors that bracket the control: where they agree within 20 dB, the
  signal difference against the nearest is the artefact; where they disagree, the power excess, never below 0, and
  the band is flagged. (The first build took the smaller of the two, which the DSP library's review showed could pick
  a cancelled excess and hide the artefact.)
- **A switch's abruptness varies with where in the waveforms it lands**, by the difference's crest factor, for clean
  and instant switches alike. Over 512 seeds Keel's own one-pole to 99 % in 5 ms reached A -31.2 dB and instant
  switches went down to -34.4 dB; eight calibration seeds left a clean switch failing one scoring seed in eight, so
  the threshold is calibrated on 128 per shape. About 1 % of single instant switches still pass, at full size (C -27
  to -34 dB): they land where the two states' waveforms meet, leaving a kink as gentle on low partials as the 5 ms
  one-pole's own, and no change-normalised far-energy statistic tells the two apart (normalising by the difference
  at the click's instant was tried and spread A by 40 dB). So the script switches each control six times or more at
  scattered phases and judges it by the worst.
- **A level control ramps its own carrier to silence.** DL-009's S is relative to the partial, and at the bottom of
  a level ramp Keel's own smoother, read per frame, read S -49.5 dB at -109 dBFS, while the same level read once per
  tick reached -86 dBFS: hence an absolute floor at -100 dBFS. A floor relative to the render's loudest carrier, the
  first build's, made a verdict depend on what else the script played.
- **Two update periods whose images lie within the window's main lobe of each other cannot be told apart** by worst S
  or by failing bands at 10 ms (a 32-frame staircase: 339 failing bands at P = 32, 348 at P = 37). A second pass
  with a 50 ms window over only the bands no other period shares names it: 23 failing at P = 32, none at P = 37. The
  long window alone is not enough (32 against 6): a few images of the two grids still share its main lobe.

Check 9's click part is built on both (`tests/conformance/processor/processor_conformance.hpp`, `Clicks`): off
unless a model sets `MovingControls::clicks.run`, report-only until it sets `clicks.gate`.

## Screenshot tests

`keel_ui_gpu_tests` renders on the software backend (WARP), which is deterministic and always available, and compares a scene at 1× and 1.5× with `keel/ui/gpu/tests/references/*.png` (tolerance: no channel differs by more than 12 and at most 0.5 % of pixels differ by more than 2). The actual output is written as `keel_ui_gpu_actual_<name>.png` in the working directory; `KEEL_UPDATE_REFERENCES=1` regenerates the references after an intended change (docs/UI_DESIGN.md §5). Hardware backends stay within the tolerance because coverage is computed on the CPU.

**A real window.** A headless scene measures text with nominal metrics, has whatever size the test gives it,
and receives only the input the test sends, so it cannot see a layout squashed by a small window, a height
that only fits the nominal fonts, or a tooltip left above a sheet opened from outside the scene. On
2026-09-25 the standalone app's settings sheet passed five headless tests and showed all three faults in
real windows. `scripts/app_window_shot.ps1 -Exe <app.exe> -Out <prefix> [-MenuCommand <text>]` starts a
standalone app on the null audio backend, prints its title and its window menu's commands, captures the
client area with `PrintWindow` (which works on the locked 200 % display), optionally chooses a menu command
and captures again, and closes the app. Look at new or changed UI that way before calling it done, then
turn what the picture shows into a headless check and fault-inject it.

## Configurations that matter

Guarded is the configuration in which realtime tests are meaningful: optimised, assertions on, allocation interposition on, `_ITERATOR_DEBUG_LEVEL=0`. Debug catches contract violations but MSVC Debug is not realtime-clean because checked iterators lock. Release runs the same tests without checks.

## Fuzzing

Every parser that reads untrusted bytes has a libFuzzer target under `tests/fuzz/` (ADR-0016, M25): the JSON and binary state codecs (whatever decodes must encode, decode and encode again to the same bytes), preset envelopes loaded into a poly synth instance (the envelope, the parameter batch, the model's migrations and its matrix), MIDI 1.0, MPE and UMP decoding with the UMP encoder on what came out, the image decoders under small limits, the audio-file readers (WAVE and AIFF, which Keel parses itself, and FLAC through its vendored decoder: the header first, because that path allocates nothing and must survive anything on its own, then a decode under small limits), the standalone application's configuration document and command line, parameter text for every parameter kind, theme documents, and the Windows installer's payload trailer in an executable image, its manifest and the install record (a manifest that decodes must encode to its own bytes; a record must round-trip). Each has a seed corpus under `tests/fuzz/corpus/<name>/` (real presets, a binary envelope, MIDI bytes, reference PNGs, one small audio file per container, a configuration, a theme, parameter strings, an installer payload alone and in an unsigned and a signed image, an install record); the inputs the engine discovers accumulate in `<build>/fuzz-corpus/<name>/` between runs, so the seeds in the repository stay hand-picked.

The targets need Clang (`-fsanitize=fuzzer`): configure the `win-clangcl-fuzz` preset (AddressSanitizer, the static CRT that libFuzzer's engine is built against, every target instrumented for coverage) and build the `keel_fuzzers` target — that preset builds the fuzzers and nothing else, because the coverage instrumentation every target carries emits `__sanitizer_cov_*` callbacks that only libFuzzer's own runtime defines on Windows (the ASan runtime's thunks register them weakly and lld-link leaves them undefined), so an executable without that runtime does not link there; the suites run from the other presets. Then `keel fuzz [--target <name>] [--seconds <s>]` runs each target for a bounded time over its corpus with the sanitizer runtime on PATH, keeps crash, timeout and leak artifacts under `<build>/fuzz-runs/<timestamp>/`, and fails when any target found one; an artifact replays with `keel_fuzz_<name>.exe <artifact>`. The first campaign (two minutes per target, 2026-09-07) found no defect; its one abort was the harness comparing trees that held a NaN, which never equals itself, so the codec targets compare encodings.

## Sanitizer legs

`win-clangcl-asan` configures a Guarded build with AddressSanitizer (`KEEL_SANITIZE=address`). clang-cl instruments; because the linker is lld-link, which takes no `-fsanitize`, the runtime is linked by name from the compiler's resource directory (`KEEL_CLANG_RT_DIR`, found at configure time) with the runtime thunk that matches the CRT, and the STL's container annotations are switched off, which the prebuilt runtimes were built without (docs/BUILDING.md). `ctest --preset win-clangcl-asan-guarded` runs every suite, plug-in bundles included, and puts `clang_rt.asan_dynamic-x86_64.dll`'s directory (`<LLVM>/lib/clang/<version>/lib/windows`, the version of the compiler that built the tests) first on each test's PATH itself: at the end of configure, every test registered in the directory that called `keel_configure_project` and below it gets that prepend (cmake/keel_options.cmake names what it cannot reach, such as a test discovered when ctest runs; Keel's tree has none). First, not merely present: a sanitized executable loads the first copy of that DLL on PATH, and inside `scripts\win-env.cmd` that is Visual Studio's own, built from another LLVM, under which a test dies before its first line (`Failed to find sanitizer DLL export '__asan_wrap_atoi'`). High Wired Nerves found that on 2026-09-23 with 66 of 91 entries dead. A sanitized executable run by hand needs the same directory first on PATH. MSVC's own `/fsanitize=address` is compiled and linked the same way but is not one of the legs; its runtime comes from Visual Studio's environment, and the prepend does not apply to it. Results: 92 of 92 entries at 7413dd6 on 2026-09-24, the products included. A second run of the same binaries, the first inside `scripts\win-env.cmd` with the prepend, passed 91: `highwirednerves_intelligence_tests` was reported as reading an unmapped address inside a sort in `graph::DependencyGraph`. The report does not hold up. The instruction it names is a `testb` that cannot fault, and the registers it recorded do not produce the address it reports. It did not recur in 30 whole-suite runs under AddressSanitizer (High Wired Nerves' check, some with stack-use-after-return detection and a 2 GB quarantine), in ten runs of that case alone, or in the full run on d0802f9, which passed 92 of 92. Nothing ties it to High Wired Nerves' code; its cause is not verified. If it recurs, disassemble the reported pc first. Earlier: 43 of 43 on 2026-09-08, 45 with the two demo products a `keel new` run scaffolds. ThreadSanitizer, UBSan and RealtimeSanitizer stay Linux and macOS presets until those machines exist.

**Time limits.** Every suite registered through `keel_add_test`, every Catch2 suite and the visual showcase's checks
have a limit of 900 s, since 2026-11-12 (300 s and 600 s before). In a sanitizer build the limit is four times as long
(`keel_test_timeout`, cmake/keel_targets.cmake), since 2026-10-03. A limit catches a suite that hangs; it is not a
measure of speed. Tests that set a shorter limit of their own (60 to 180 s, and 600 s for `keel_check_install`) keep it.
- **Why 900 s** (the owner's choice of three options, 2026-11-12). Gates on this machine run beside one another, and a
  single-threaded suite gets a share of a core: on 2026-10-14 `collision_lab_tests` (median 14 s) and
  `keel_bad_memory_tests` were cut off at 300 s in one MSVC Release leg of Bad Memory's gate, and passing runs had
  reached 286 s. In 1,444 gate legs from 2026-09-21 to 2026-10-14 no timeout was a hang: each was load, a gate run
  below normal priority, or a machine asleep. The rejected options were a longer limit on gate trees alone, which
  makes them differ from everyone's own trees, and one re-run of a suite that timed out beside other runs, which
  fails again when the load persists. The cost of the choice: a suite that does hang takes fifteen minutes to say so.
- **What the sanitizer costs.** AddressSanitizer runs most suites three to five times slower. A suite that feeds an
  instance a great many small blocks runs about fifteen times slower, because each block's fixed cost is
  instrumented.
- **Why the limit moved.** High Wired Nerves' intelligence suite took 15 to 17 s in the compiler legs and 303 s
  under the sanitizer: 253 s before the parameter snapshot was published after every block, and 303 s after.
- **What it caught before.** That suite and the DSP suite both stopped at 300 s in sanitizer legs that day, under
  other sessions' load, and found nothing else.

## Device suites under load and contention

Verification legs share one machine (the four-leg verify and the AddressSanitizer leg run side by side), so `keel_devices_tests` is written for a loaded machine and for another copy of itself running in a second build tree.

- **Several trees at once.** Without `KEEL_TEST_EXCLUSIVE=1` the suite opens shared-mode streams only, and shared-mode clients coexist. On 2026-09-10 the whole suite from the MSVC Guarded and AddressSanitizer trees, started at the same moment, passed 30 rounds, and their WASAPI cases 15 more. Legs need not serialise it.
- **CPU load.** `null_stream_paced_runs_on_its_own_thread` used to require 10 to 40 callbacks in a 150 ms sleep, and failed at both ends beside a parallel build. The stream's thread starts at normal priority and raises itself only once it runs, so its first callback came up to 138 ms after `start`; the test thread woke up to 55 ms late (measured under 160 normal-priority CPU burners on 32 hardware threads; M49's AddressSanitizer leg failed the ceiling beside an MSVC Release build, with no other device suite running). The case now waits for 30 callbacks with a 10 s deadline, requires no more callbacks than the clock allows between `start` and `stop` (exact, because the stream never runs ahead of its schedule), requires at least a third of the periods on the stream's own timeline (1.00 to 1.09 of the clock under that load), and prints what it measured. It has passed 186 runs since, 140 of them under that load. The WASAPI time bounds have about 340 ms of slack and passed every loaded run.
- **An endpoint held in exclusive mode.** Only a client holding the output in exclusive mode contends: `KEEL_TEST_EXCLUSIVE=1` on another run, or an application such as a DAW. WASAPI then refuses every other client, shared or exclusive, in any process, with `AUDCLNT_E_DEVICE_IN_USE`, which the backend reports as `Busy` with the cause in its message. The shared cases fail with that reason printed, the exclusive case skips saying the output is in use, and a shared stream already running when another client takes exclusive mode (Windows grants that request by default, and did on the test machine) ends with `failed()`, which the case prints. They fail rather than skip on purpose: a leg that reports green while its WASAPI cases did nothing is worse than one that names what to close. So `KEEL_TEST_EXCLUSIVE=1` belongs on a run that has the machine's audio to itself; set on two runs at once, the later one fails every time.
- **MIDI.** The suite opens no MIDI port unless `KEEL_TEST_MIDI_IN=1`; a port another application holds is refused as `Busy` (`MMSYSERR_ALLOCATED`), which the case prints. The test machine has no MIDI input, so that path has not run.
- **Reading a failure.** `ctest --output-on-failure` prints a failing suite's output directly under its result line, not beside the summary at the end of the log. The harness flushes what a test printed before it writes a failure, so a test's account of what happened stands above the check it explains.

## Executor suites under load

A test whose subject is results, such as the worker-count determinism tests of `keel_rt_tests` and `keel_conv_tests`, runs its audio thread on the test's own main thread at normal priority, while the executor's two deadlines are timing: the audio thread's block budget, and the level barrier a pool's worker waits at (`rt::WorkerPool::Config::barrierNanos`, 500 ms by default). Either deadline passing abandons a block, and the test fails although every result it computed was right. `conv_output_is_identical_under_every_block_plan_and_worker_count` did that on both Guarded legs of one gate on 2026-10-01, beside another session's job holding about ten cores: one block silent and everything after it different, because the engine restarts its tail after an abandoned block.

- **Two paths, both through the test's own thread.** An instrumented copy logged every task's start and end with each thread's own CPU time. In all 26 abandoned blocks it recorded, the thread that had lost the CPU was the test's. Preempted 50 to 78 ms (192 normal-priority CPU burners on 32 hardware threads), it came back past its 50 ms budget and gave up at the next barrier, where the worker it waited for was microseconds from done (12 blocks). Starved 2.3 to 2.6 s while it held a task (the test process at BelowNormal under 64 burners), it left a worker to give the job up at the 500 ms barrier (14 blocks). No wake was lost. A worker that never woke would get every later dispatch of its pool refused, and across 62,951 dispatched blocks one was refused (a worker back late from the block before); the slowest of 147,179 logged wakes took 451 µs.
- **Rates.** The unmodified Guarded test, one process per run as ctest runs it: 0 of 500 runs with no contention, 0 of 992 under 32 burners, 0 of 195 under 192, 1 of 946 beside a full parallel build in another tree, and with the process at BelowNormal under 64 burners 8 of 10 alone, 4 of 5 with three other test loops beside it and 3 of 21 with five (how hard a thread is starved depends on everything else that runs). The same load starves a long-lived process far more than a short one: the instrumented copy, running 180 passes in one process with its probes off, failed 6 of 180 under 192 burners, and 0 of 444 at one pass per process. `executor_results_do_not_depend_on_the_worker_count`, whose budget had been 5 s since 2026-09-24, failed 14 of 63 runs at BelowNormal under 64 burners: a budget alone leaves the workers' barrier.
- **After the change.** In two rounds at BelowNormal under 64 burners, each binary looped beside its unmodified counterpart: the convolver's determinism test failed 7 of 26 runs before and 0 of 21 after, the executor's 13 of 47 before and 0 of 19 after, and the two abandonment tests below passed all 43 and 21 of their runs.
- **The rule.** Such a test gives both deadlines a value no scheduler delay reaches (`kNoSchedulerDelayReaches`, 60 s, in each file), and abandonment is tested on its own, deterministically. `executor_a_pool_worker_waits_at_a_barrier_as_long_as_its_config_says` holds a task past a 5 ms barrier and past a raised one longer than the default. `conv_an_abandoned_job_is_silent_until_it_lets_go_and_the_tail_restarts` stalls one job through its worker source (a level marked handed out and never run). It checks the silent block, the block the late job still held, the one reset and the tail against a fresh engine's.
- **The rest of the suites, 2026-10-02.** Four more tests paired a pool with a finite budget and the default barrier and expected no abandoned block, and they follow the rule now: `graph_parallel_output_is_bit_identical_for_every_worker_count` (a 50 ms budget until then), the worker-count check of the graph node conformance (200 ms), `grains_engine_output_is_independent_of_the_worker_count` (20 ms for each control period's job) and `poly_synth_output_does_not_depend_on_the_worker_count`, whose test host passed no budget, so that the instance derived 10.7 ms from 512 frames (`processor::testing::Host::setBudgetNanos` hands it one now). So do `graph_parallel_block_is_realtime_safe` and `poly_synth_parallel_block_is_realtime_safe`, whose last check needs every block dispatched: an abandoned block is followed by a serial cool-down, and a pool refuses a block while a worker is not back from the one before. The budget also bounds how long the audio thread waits for that worker, which is a third way to fail a count of parallel blocks.
- **Their rates.** At BelowNormal under 64 burners, each binary looped beside its unmodified counterpart, one pair at a time: the poly synth's worker-count test failed 3 of 14 runs before and 0 of 13 after. Each failure had an abandoned block, and one run also had, under another worker count, a block the pool refused, which left the output identical and the count at 11 of 12. Under the same load the graph's worker-count test passed 15 runs before and 14 after, and with all eight binaries looping at once nothing failed (graph 16 and 15 runs, grains 21 and 21, poly synth 14 and 16, node conformance 3 and 3). Why these fail so much less often than the convolver's test was not measured. Read from the code, their tasks are a few microseconds of work, where the executor test's spin for 20 µs each and the convolver's run a partition level's transforms, and load abandons a block only when the test thread loses the CPU while it holds a task, or before a barrier with its budget spent.
- **The CPU taken away on purpose.** A scratch tool, not committed, did to the test's main thread what the starved runs had recorded. Each process was created suspended, so that its first thread was in hand before it ran, and then that thread was suspended for 600 ms after every 1 to 10 ms of running, with the workers left alone. The before and after binaries of each suite looped side by side, six processes in all, with no burners. It is not a light load. While a main thread is suspended inside a block, its pool's workers spin at the level barrier, for up to the barrier's length and at their own priority: High, or the MMCSS time-critical priority the grain engine's test asks for. Run that way beside another session's gate, it is the likely cause of a timing failure there: `jobs_a_waiter_is_woken_when_the_job_ends_not_at_its_deadline`, whose job pool runs below normal, ran about twenty times slow. The unmodified tests failed and the changed ones did not: the graph's 5 of 79 runs before and 0 of 75 after, the grain engine's 26 of 93 and 0 of 87, and the node conformance 3 of 7 and 0 of 7. In two of the graph's failures the output was identical and 39 of 40 blocks parallel: the budget, spent while the thread was suspended, cut short its wait for the worker, and the pool refused the next block. The graph's other three failures counted an abandoned block, and so did each conformance failure: one block under one worker, for the pass, latency and oversample-group kinds. The grain engine's test counts no abandoned jobs; its output differed from the reference by one control period of 32 frames, the segment one job renders, in 23 runs, by two periods in 2, and by 1,472 frames in 1 (these binaries predate the engine's late-job fix).
- **Left as they are.** A test whose subject is abandonment or a worker's lifetime keeps its deadlines, so a block outside that subject can still be abandoned by load. In `keel/graph/tests/parallel_test.cpp` these are the stalled-worker test (its warm-up and recovery blocks share `renderRuntime`'s budget, 60 s since 2026-10-02, but its pool keeps the default barrier), `graph_serial_blocks_run_whole_after_an_abandoned_job` (its last block, on a fresh pool, at 50 ms) and `graph_a_retired_plan_waits_for_the_worker_that_holds_it` (5 ms on purpose, and its last block at 50 ms). The stalled-worker test skipped in both runs of it here on 2026-10-02, "the worker never took the stalling task on this run"; the graph's deterministic abandonment test is `graph_serial_blocks_run_whole_after_an_abandoned_job`. The grain engine's handling of an abandoned job has deterministic tests of its own since 2026-10-02 (`grains_an_abandoned_job_keeps_the_engine_off_the_pool_until_it_lets_go` and the four after it), and so has the poly synth's since the same day (`poly_synth_a_late_chunk_task_reads_only_what_its_job_was_given` and the three after it). Load cannot change what the poly synth's four see: the block meant to be abandoned has its tasks held by a worker source until the test lets them go, so its 2 ms budget always passes first, every other block runs without workers, and every wait is for an order the test imposes, with 60 s to happen in.

## Stream suites under load

Three tests make a reader wait on a worker thread that loads pages: `keel_audiofile_tests`' concurrent-seek test and
loading tripwire, and `keel_sampler_tests`' discontinuous reads. Each stopped at its hit target or at a 120 s deadline
commented as "a hang guard, not a throughput requirement", and then required the whole count, which made the deadline
exactly that. On 2026-10-13, with five gates in flight, the concurrent-seek test read 6946 of its 10 000 hits in the
120 s on COLLISION's clang-cl Release leg, 58 a second where about 50 000 is usual, and failed correct code.

- **The rule.** Such a test fails a hang and not a slow machine. `HitGuard`, in each file, stops at the target and fails
  when 30 s pass without a hit; Windows runs a ready thread it has starved for about 4 s. Past 120 s it lets a run
  that is still making progress stop short and print how far it got. Every hit read is checked either way.
- **Proved.** A worker stopped before the first read fails all three tests at 30 s. A guard that stops at half the
  target fails. A reader slowed to 15 ms a hit passes, at 6160 of 10 000 hits in 120 s, where the old form failed.
- **And the gate says so.** A red verdict from `scripts/four_legs.ps1` names the other runs' ctests, builds and links
  that were running when a leg's tests failed.

## Job pool suites under load

The job pool's tests in `keel_base_tests` (`keel/base/tests/job_group_test.cpp`, `job_pool_test.cpp`) wait on the
pool's threads, which run below normal priority (ADR-0050 rule 9), so other runs at normal priority hold them off. On
2026-10-14 A Moment In Time's clang-cl Guarded leg failed `jobs_wait_idle_and_close_cover_every_running_job_of_the_group`
at `job_group_test.cpp(327)`: the test gave its two jobs 10 s to be seen running together, and each job gave the other
5 s. The suite took 86.75 s that run; the same binary alone passed 5 of 5.

- **Two kinds of wait, kept apart** (`job_test_support.hpp`). A wait for the work - a job to start, a gate to be
  reached, a group to go idle - fails only a hang: `kNoSchedulerDelayReachesMs`, 60 s, and `becomesIdle()`, which
  fails only when the pool finishes no job for that minute, so load can stretch a group's work as far as it likes.
  The wake - that a waiter returns when its job ends rather than at its deadline - is the question of
  `jobs_a_waiter_is_woken_when_the_job_ends_not_at_its_deadline` alone, with a 60 s deadline and half of it allowed.
  A wait that reaches its deadline still finds the job done, so no other wait can see a missed wake, and
  `becomesIdle()` waits in 100 ms slices so that one costs each of them a slice.
- **The cover test ends its own overlap.** Its jobs stay until the test has seen both running, then 30 ms more, so no
  clock inside a job decides whether the two ever run at once. It prints how long the jobs took to start and how long
  waitIdle and the close waited.
- **Why the slices matter.** With a pool whose finishing job wakes nobody, the old suite ran into ctest's 300 s limit
  inside `job_pool_threads_do_not_grow_with_the_number_of_groups` (a hundred rounds of 10 s waits), so the waiter test
  never ran and a gate would have reported a Timeout naming nothing. Now the suite finishes in 200.7 s with that test
  alone failing, its two waits at 60 000.9 and 60 012.7 ms.
- **Proved** on MSVC Guarded, each fault built, its binary copied and the source restored. A pool that never starts a
  job fails the cover test at its start wait, after 60.3 s where it was 10.2 s; the whole suite then runs into the
  300 s limit after 35 of its 73 tests, its first failures named (before: 121 s and 20 failures). waitIdle ignoring
  running jobs fails the cover test (0 of 2 finished) and the cancel test. Two jobs over a group's limit fail the
  concurrency test (a peak of 3, 6 slots out of range). A close that does not wait fails the cover test (2 of 4) and
  two pool tests. waitIdle not refused on a pool thread fails the refusal test (60 001.85 ms against 30 000) and its
  report count.
- **Not reproduced.** The unchanged binary, the bounded one and a variant with normal-priority pools ran side by side
  for 421 rounds of the whole suite under that afternoon's load (other gates' ctests and up to 21 compilers): all green, and
  the bounded tests as fast as the old (median 1.4 s). Normal-priority pools in the tests were tried and not kept: no
  measurement showed the bounds to be short, and the tests keep the priority products ship.
- **The gate's own priority.** A gate started below normal beside gates at normal priority starves: on 2026-10-14 the
  framework session's gate on ad004520 ran that way, `keel_visual_showcase_colour_vision_concepts` (median 7 s over 258
  gate passes) timed out on both clang-cl legs, and `keel_cli_tests` took 1257 s (median 23 s). `scripts/four_legs.ps1`
  now raises itself to normal priority before it starts anything, and `scripts/gates.ps1` prints each live gate's.

## Editor suites: the host's frame comes first

An editor test that attaches a view to whatever frame happens to exist, or sizes the frame from the editor after
attaching, cannot see the fault it is most needed for: a window that does not cover what the host allocated
(docs/adr/0047, the amendment of 2026-11-11; found in products on 2026-10-29). The rules, from that incident:

- **The frame is allocated before the editor attaches**, at the exact client size the case is about, with
  `formats/testing/host_frame.hpp` (`createHostFrame`, `allocate`, `clientOf`). `allocate` returns false when
  Windows did not give the size asked for; the test requires it.
- **Coverage is compared with `==` on both axes**, frame client against window client against the size the view
  reports, straight after attachment and with no corrective call in between. `<=` passes the defect.
- **A native change is made natively**: the parent alone, the child alone, both, with no `onSize` or `set_size`
  from the test. The adapter is expected to notice on its tick.
- **A wait ends on what it waits for** and is bounded at 60 s, as everywhere else in this document; ticks are
  counted through the editor's own poll, not slept for.
- **A test host behaves like one.** A fake `IPlugFrame` or `clap_host_gui` that answers yes resizes its frame;
  one that refuses leaves it. Three older tests had hosts that said yes and did nothing, which no host does and
  which hid the difference between asking and being given.

## Planting a fault

Every new check is run against the fault it exists for (the rule is the repository's; this is how it has gone
wrong). Copy the file aside, replace one piece of text that occurs exactly once, build, run, put the copy back
and compare its hash; a run stopped in between leaves a note the next run acts on first.

- **A fault that does not compile proves nothing.** With warnings as errors, a planted line that leaves a
  variable unused fails the build, and a script that then reports "exit 1" has reported the compiler. Record it
  as not built, and plant it again in a form that builds. Two of twenty-six did this on 2026-11-11.
- **A fault that survives is a finding about the test**, or about the leg: a use-after-free with no observable
  effect is caught by the AddressSanitizer build and by nothing else. Plant it there before writing that down.
  On 2026-11-11 a fault recorded as "only the sanitizer can see this" was planted in the sanitizer's build and
  passed there too, and its record was wrong until then.
- **Make the wrong thing visible without a sanitizer where it can be.** `keel/ui/core/tests/scene_lifetime_test.cpp`
  gives its elements an allocator that hands a destroyed element's storage to the next one made, so a pointer
  kept too long points at the newcomer and an ordinary check sees it. **The same trick blinds a sanitizer:** a
  recycled block is never freed, and reading it is no fault to AddressSanitizer. Three guards in that file whose
  fault only re-reads the element could not have failed on any leg until their test was given elements that
  are freed for real; then the sanitizer's build reported each. A test uses one kind of element or the other.
- **Filter to the test that fails at once.** Under a planted fault every wait bounded at 60 s runs to its bound:
  one platform fault ran 31 editors' waits for a quarter of an hour before it was stopped and run again on the
  one test that asserts without waiting.
- **Nothing else builds from the worktree while a fault is in it**, and nothing is committed.

## Status

| Leg | Suites | Result (2026-09-03) |
|---|---|---|
| Windows x64, MSVC 19.44 | base 36, rt 21, simd (baseline + avx2 units), audio 9, events 12, processor 13 + tick iterator 9 (Catch2), processor conformance 2 models, render 20, graph 18, formats/clap 13, reference chain 4, image 6, ui/paint 24, ui/text 4, ui/gpu 21 (WARP, reference screenshots incl. text at three scales), ui/core 24 (incl. the semantic identity: stable across rebuilds, dead ids that never resolve again, a surface that outlives its scene), ui/platform 14 (hidden Win32 windows driven by synthetic messages; the system clipboard round trip only with `KEEL_TEST_CLIPBOARD=1`, a real file dialog only with `KEEL_TEST_FILE_DIALOG=1`; seven accessibility tests that ask the UI Automation provider what a client asks, one of them a real `IUIAutomation` client driven from a thread of its own while the test thread pumps, so no screen reader is needed. The two that go through UI Automation's own machinery first ask it about a plain sentinel window with a minimal provider of their own: when it refuses that too, UI Automation is not answering in the session, and they say so and skip that part instead of failing. It refused Keel's windows machine-wide for a while on 2026-09-25 and 2026-09-27 and voided two gates, cause not established. A sentinel recognised with Keel's window refused still fails.), ui/widgets 29 (incl. the gallery screenshots at 1x and 2x and the structure page that shows the tree and the table, a tree opened, selected and walked from the keyboard with a branch filled the first time it is opened, a table's column layout, header sort request and rows read as their cells, the text field, the list view, and the semantics: a product's own name for a control beating what the control says about itself, a range reading in the units the person is shown through an exponential curve, a value edit bracketed exactly as a pointer drag, stepped increments, modal containment of the keyboard and of every verb, a thousand-row list as one node with items, a hit test that reports disabled controls, and typed coalesced change events), ui/bind 16 (the binders, the preset bar and browser, undo, an editor that destroys its scene before its history, the matrix panel learning a controller without the product polling, and a binder that forgets a control which left the tree without unbinding), ui/hotreload 2, devices 15 (14 run, exclusive skipped), formats/standalone 8, app 7, formats/vst3 14, dsp 140 (Catch2, 227,957 assertions) + 13 harness, state 114 (Catch2, 246,971 assertions), params 67 (Catch2, 1,859,919 assertions), guard conformance 7, layering | Guarded and Release green on MSVC and clang-cl (2026-09-04, M8) |
| Windows x64, clang-cl 22.1.8 (`-Wfunction-effects` as error) | same | Guarded and Release green |
| Windows x64, clang-cl 22.1.8, AddressSanitizer (Guarded) | 92 ctest entries, the products and plug-in bundles included | 92 of 92 at 7413dd6 and at d0802f9 (2026-09-24); between them one run of 91 of 92, whose one report does not hold up (Sanitizer legs) |
| Windows x64, clang-cl, libFuzzer targets (`keel fuzz`) | 9 targets over their seed corpora | no findings in two minutes per target (2026-09-07); re-run after M41, no findings (2026-09-08) |
| macOS, Linux (TSan, UBSan, RTSan) | presets defined | not yet run |

## Planned

Golden renders with `render`; the fuzz targets exist since M25 (above). The smoothers have a unit suite of their own since 2026-09-30 (`keel/dsp/tests/smoother_test.cpp`: every time the 99 % convention accepts settles on its target, per sample and per tick, and an approach is the plain recurrence tick for tick until single precision stalls it); before that the parameter pipeline's tests and the DSP-unit conformance fixture were all that covered them.
