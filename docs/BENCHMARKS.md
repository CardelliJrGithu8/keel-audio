# Keel — Benchmarks

The Linear finite-extreme repair adds five `dsp_linear_limits_*` rows: zero work, integer and
fractional ordinary audio, and integer and fractional opposite finite extremes. Fixed input
avoids output feedback; volatile scalar tap/fraction loads prevent constant-folded inputs.
Their load cost and scalar output sinks are included in the rows, not subtracted from timing.
Record raw JSON and before/after RT canaries. Loaded-machine timing does not qualify speed,
regression or callback-deadline claims. Source: keel/dsp/bench/linear_bench.cpp.

The same-frame linked STFT slice (ADR-0057) adds five `spectral_stft_stereo_*` rows: legacy and
linked zero-work calls, legacy and linked identity at 1024/256, and a linked shared mask. Input
channels are fixed tones in distinct buffers, so repeated timing does not feed the output back
into the next call. Record raw JSON and machine state; loaded-machine timing is descriptive and
does not qualify a speed, deadline or regression claim. Source: keel/spectral/bench/spectral_bench.cpp.

Status: M1 (2026-09-03). Policy in docs/adr/0016: no performance claim without a benchmark; CI compares against committed baselines and rejects regressions above 5 %.

## Harness

The M61 nonlinear research fixture records first-order clipping alias measurements and six CPU
cases separately from established CI baselines: [ADAA results](../benchmarks/research/adaa-2026-09-11/README.md).
It compares hard/cubic float/double processing with memoryless float cost, discloses filtering and
delay, and retains the failed initial cubic quality hypothesis. No overall framework speed claim follows.

The M61 [custom-curve snapshot](../benchmarks/research/curves-2026-09-12/README.md) records
2/5/64-point float/double ADAA cost, memoryless controls, alias measurements and a deliberately
failing global-prefix integral. The per-case budget and response limits are explicit.

The M61 [cubic-curve snapshot](../benchmarks/research/cubic-2026-09-12/README.md) adds C1
interpolation, independent Hermite/Simpson tests, a failing trapezoid control and measured
quality/CPU tradeoffs against the same cubic memoryless transfer and the existing linear curves.

The M61 [oversampling composition snapshot](../benchmarks/research/oversampling-2026-09-12/README.md)
compares six modes through identical transfers, with periodic warmup, fundamental/peak levels,
linear gain/phase measurements, dense FIR references and measured CPU cost. Nominal fractional
delay and filter overshoot are explicit; this is an installed example, not a compensated host wrapper.

M56-C1 records fixed-ratio SRC tone/dense-response fixtures and four float/double CPU cases per
compiler: [rate-conversion results](../benchmarks/research/rate-2026-09-12/README.md). It reports
input-frame cost, lookahead, storage and a deliberate unscaled-cutoff regression; these research
records do not replace CI baselines or establish an all-ratio quality/deadline guarantee.

M56-B3 adds [loop-overlap CPU records](../benchmarks/research/crossfade-2026-09-12/README.md)
with native/pitched one/eight-voice cases and zero-overlap controls. These time prepared, warm-cache
512-output-frame callbacks; they do not measure disk servicing or establish a deadline.

M56-B2 adds [streamed sampler CPU records](../benchmarks/research/pitch-2026-09-12/README.md):
native and fixed-pitch mono loops with one/eight voices, measured only after the single cache
page is loaded. The different pitch/output rates are explicit; these are cost profiles, not
quality-equivalent speed comparisons or disk-load measurements.

`keel/bench` is an in-house harness (Google Benchmark lacks the audio-specific metrics we need, docs/DEPENDENCIES.md). A benchmark is a function that prepares its fixture and hands the hot loop to `state.measure`:

```cpp
#include <keel/bench/bench.hpp>

KEEL_BENCH(audio_fill_2x512_baseline) {
    const NonRealtime nrt;
    Buffer<float> buffer(nrt, 2, 512);
    state.setFrames(512).setSampleRate(48000.0);
    state.measure([&]() noexcept { fill(buffer.view(), 0.5f); });
}
```

`measure` runs warm-up iterations, then times iterations (monotonic clock and cycle counter) until both the minimum iteration count and the minimum duration are reached. Reported per benchmark:

| Column | Meaning |
|---|---|
| median, p90, p99, min, max, mean ns | wall time per call, taken over the samples, where a sample is the mean of `batch` calls (below). On a row with batch 1 they describe single calls. On a batched row min, p90, p99 and max describe the spread of batch means, not of single calls: one slow call in a batch of thousands barely moves its sample, so those columns say nothing about single-call tails; the median is still the per-call estimate. In the Release baseline 105 of 196 rows are batched (up to 32 768 calls per sample, at least 5 480 samples each) |
| `*` after p99 | the row has fewer than 299 samples, the smallest n for which a set of independent samples is 95 % likely to hold a value above the true 99th percentile (`minSamplesForTail`, `keel/bench/statistics.hpp`), so its p99 is underpowered, and below 52 samples the cell is simply the sample maximum. A line under the table says so. The mark is for the failing side only: 299 samples or more do not make p99 reliable, and at any sample count p99 is a point estimate with no confidence interval. In the Release baseline 26 rows are marked, all at batch 1 (GPU and editor frames, grain engines; the fewest samples 21). The JSON has no flag for it: every row already carries `samples` |
| `cycles_median`, `cycles_mean` (JSON only) | the cycle counter's delta per iteration. **The counter is the TSC, which ticks at a fixed rate, not at the core's clock** (2.419 GHz on this machine, whatever the boost), so these are the wall time in another unit and dividing them by an operation count gives no "cycles per operation". The table dropped the column on 2026-09-21 after UnReal Reverb did exactly that division, predicted about 4x from interleaving filter chains on the strength of it, built it, measured -9 % and +24 % instead and reverted it. `busy` below is their ratio |
| busy | the mean of those cycle samples divided by their median: 1.0 on a quiet machine, larger the more contention the run met, because a mean carries the outliers a median rejects. Any row at 1.5 or above prints a line under the table saying so, and the JSON carries `cycles_median` and `cycles_mean` separately. **Until 2026-09-21 `cycles` was a mean printed beside columns that were all medians, with nothing saying so**, and on a loaded machine the same run read as steady or catastrophic depending which column was looked at: five runs at 100 % load spread the cycles 100 % to 366 % while the budget percentage spread 3 % to 8 % (A Moment In Time). Two sessions drew wrong conclusions from that in one afternoon. Both distributions now come from one function (`keel/bench/statistics.hpp`), and `keel_bench_tests` pins the arithmetic on samples with a known median and mean, so no timing is involved |
| onCPU | this thread's CPU time over the run's wall time (JSON `occupancy`): below 100 % the thread was descheduled. A full 100 % does not clear a run - with the load on the processors the runner is not pinned to, occupancy read 100 % while the median sat 46 % high (`keel/bench/statistics.hpp`) |
| load | the whole machine's busy fraction over the run (JSON `machine_load`; read from the system's CPU times on Windows, 0 elsewhere). The only one of the three signals that caught every contended case measured, so the runner counts the rows above 25 % and says so under the table |
| batch | calls timed together as one sample, calibrated so a sample spans at least 20 us of the 100 ns clock |
| ns/frame | median divided by `setFrames` |
| budget % | median as a percentage of the realtime budget `frames / sampleRate` |
| ns/item | median divided by `setItems` (queues, arenas) |
| allocs | heap allocations per iteration, counted by the guard's interposition (Guarded builds only; `n/a` elsewhere) |

Executables: `keel_<module>_bench` for every module with a `bench/` directory. Options: `--filter <substring>`, `--json <path>`, `--min-seconds <s>`, `--list`, `--no-pin`.

**Core pinning.** On a hybrid CPU the runner pins its thread to the performance cores (`base::performanceCoreMask`, the highest efficiency class Windows reports) and records the mask as `pinned_mask` in the JSON; `--no-pin` lifts it. The reason is measured: Windows moves a busy normal-priority thread between core kinds at will, and MMCSS "Pro Audio" does not hold it on a performance core either. The grain engine's batched Hermite kernel at 4 000 grains took 16 ms per block on a Raptor Lake P-core and 55 ms on an E-core (the scalar loop 23 ms and 47 ms), so an unpinned run reports whichever core the scheduler chose that second. Worker threads of an `rt::WorkerPool` are not pinned: they hold MMCSS Pro Audio, as a product's would, so the worker rows include the scheduler's placement. Baselines taken before M20 were unpinned; rows that moved by more than the threshold when re-measured pinned were merged with that note.

**The last resume from sleep** (2026-10-07, backlog row 102, UnReal Reverb's ask). Under the pinning line the runner
prints when the machine last woke, as `the machine resumed from a 2 h 6 min sleep 6 h 6 min ago`, and records it as
`resumed` in the JSON (`known`, `slept_seconds`, `seconds_ago`). UnReal Reverb's rows were taken 48 minutes after a
four-hour battery sleep, none of them across it, and their canary read 3.4 ns: the machine catching up, which
nothing in the output could say. Under an hour the line adds "read the spsc canary before trusting this run". That
hour comes from the one measured case and is a prompt, not a verdict. The record is the System log's
Power-Troubleshooter event 1 (`keel/bench/resume.hpp`), the one `scripts/four_legs.ps1` reads for a gate's legs,
which carries the whole episode. Kernel-Power 42/107 pairs include momentary wakes inside a long sleep. Elsewhere
than Windows the line says the resume is not read.

## Baselines

`benchmarks/baselines/<platform>-<cpu-class>-<compiler>-<configuration>.json` holds the merged results of all benchmark executables for one machine class. Release baselines are for timing, Guarded baselines for allocation counts. Compare a new run against a baseline:

```bash
python scripts/bench_compare.py benchmarks/baselines/windows-x64-raptorlake-msvc-release.json current.json --fail-on-regression
```

Baselines are updated deliberately in a commit whose message explains the change; a benchmark that changes by more than 5 % without such an explanation is a regression.

`keel bench --compare` and `keel bench --merge` (docs/TOOLING.md) run every benchmark executable of a build tree and apply the same comparison and merge; `keel bench --only <name>` restricts the run. Every `*_bench` executable counts, a product's included: High Wired Nerves' `highwirednerves_engine_bench` is named by its target, not `keel_*` (their ask, 2026-09-19). The default baseline is the one file whose name ends in `-<compiler>-<configuration>.json` for the compiler the run's own JSON names, so a clang-cl baseline lives beside the MSVC one; with no such file, the one file ending in `-<configuration>.json`; anything else needs `--baseline`.

The protocol before a merge, on this machine, which is shared with other sessions' builds and with games: the machine quiet and on mains power, the canary `keel_rt_bench --filter spsc` at its pinned value (about 1.6 ns here), and the idle floor read before and after the run. On battery this laptop runs its cores far below their maximum frequency at any load. On 2026-10-05 Windows reported it discharging with the cores at 46 to 51 % of that frequency, and in the two minutes before, the canary had read 2.6 and 3.1 ns with the machine 13 to 14 % busy. With the charger back in, it read 1.6 to 1.7 ns whenever the machine was quiet. Windows reports the charger as `PowerOnline` in `root/wmi`'s `BatteryStatus`. Reproducing an old number under load proves nothing - two contended windows can agree - and a floor reading cannot see one busy core, so the spread between rounds is read too; a run whose floor moved is discarded, not averaged.

## Current baselines

| File | Machine | Notes |
|---|---|---|
| `windows-x64-raptorlake-msvc-release.json` | Windows 11, Raptor Lake (AVX2, no AVX-512), MSVC 19.44 | timing |
| `windows-x64-raptorlake-msvc-guarded.json` | same | allocation counts; every realtime primitive reports 0 allocations per iteration |

Numbers are recorded in the files, not repeated here; the comparison script is the reference. The first baselines were taken on a shared desktop rather than a dedicated runner, so treat them as indicative until a dedicated benchmark machine exists. The Release file was re-measured whole on 2026-09-06 (M21) with the runner pinned and the machine quiet (the canary at 1.6 ns): 77 rows moved faster, and the small-kernel rows (the reference chain, parameter rendering, graph chains, the clock read, registry lookups) read 7 to 15 % above their M13 to M15 values on unchanged code, which is the machine's state that day rather than the code; the two 4K editor whole-frame rows kept their earlier values because the shared GPU swings them by a quarter between runs. The loudness, true-peak and reverb rows (M65a, M65b) were added on 2026-09-16, pinned with the machine quiet (the canary at 1.56 ns); a repeat run read their few-microsecond rows up to 12 % apart, the reverb rows within 3 %. The compressor and limiter rows (M65c) were added the same day in the same way (the canary at 1.63 ns), and two MSVC rounds agreed within 1.4 %. The three vocoder rows and the three spectral freeze rows were replaced on 2026-09-27 for a code change, the phase vocoder's drift fix (docs/SPECTRAL.md §3): the analysis costs about 1.5 ns a bin more, so the locked vocoder rows read 6 to 7 % higher and the freeze example's 3 to 9 % higher, while the plain vocoder reads 14 % lower. Measured old against new, alternately, in three rounds on a quiet machine (the canary at 1.5 ns, the load 3 to 5 %), then merged from one run. The nine snapshot-publication rows (the four `params_publish_snapshot_*` rows, and the processor's gain model at 2 × 32, its model at the parameter cap and both flushes) were added on 2026-10-05 for ADR-0007's amendment of 2026-10-03, whose cost is measured A/B in `benchmarks/research/snapshot-publication-2026-10-03`. They were measured pinned and merged from one round: the canary read 1.68 ns before it and 1.71 ns after, and each row's load was 9 to 18 %. Four rounds of a later run, with the laptop on its charger, also read every row at 20 % load or less. Of those five rounds, the merged round is the median on seven rows, 0.3 % below it on the cap model at 2 × 32, and 7.5 % above it on the cap model's flush. Between the five rounds the rows spread 5 to 22 %: least on the publication with an eager reader (5.4 %), most on the gain model at 2 × 32 (22 %). So a comparison at 5 % can flag these rows on noise alone. The Guarded rows came from a busier machine, its canary at 4.0 to 4.7 ns against the file's 3.37, and are there for their allocation counts: 0 in every row, in every round of both Guarded runs. `processor_instance_process_gain_2x512` and its bypassed row were not replaced. In the later run's four quiet rounds they read 381 to 400 ns against the file's 365.6, and 1 581 to 1 688 ns against its 1 631.

## What is measured today

- `base`: monotonic clock and cycle-counter reads, realtime-registry lookup (registered and unregistered), guard check off the realtime thread.
- `rt`: SPSC queue push/pop and 64-item bursts, four-lane inbox push and drain, mailbox publish/read, block-arena allocation, idle handoff adoption, realtime scope entry and exit.
- `audio`: fill, copy, add-scaled, scale, ramp, peak, RMS, finiteness, stereo interleave and deinterleave on 2 × 512 frames, once per available SIMD target (baseline and AVX2 on this machine).
- `events`: stream insertion in order and fully reversed (256 events), range lookups per control segment, MIDI 1.0 and UMP note decoding.
- `processor`: `Instance::process` around the reference gain model at 2 × 512 frames, processed and bypassed, and at 2 × 32 (the framework's per-block overhead); around a model that does nothing with a table at the 1 024-parameter cap, at 2 × 32 and 2 × 512 frames; and `Instance::flush` with each of the two models. Every one of them includes the parameter snapshot the instance publishes after each block and flush (ADR-0007's amendment of 2026-10-03), which is most of what the cap rows cost.
- `dsp`: per-frame cost of the reference-chain stages at 512 frames (polyBLEP saw and sine, SVF low-pass, biquad low-pass, position-hashed white noise), a 1024-point real FFT, and the half-band interpolator, decimator and 4x round trip; scalar code, the SIMD dispatch comparison is still to come.
- `examples/reference_chain`: the whole chain through `Instance::process` at 2 x 512 frames with the filter off and in each of its three modes (pipeline, lane rendering, segments and the model together).
- `mod`: one control tick with 32 global LFO connections, with 64 voices × 8 per-voice connections, and 64 note on/off pairs through the runtime.
- `voices`: a storm of 64 note on/off pairs into 16 voices per tick, and a 4-voice unison note into 64 voices.
- `examples/poly_synth`: the whole synth through `Instance::process` at 2 x 512 frames holding 16 and 32 voices (ns per voice-frame: the voices-per-core figure), 64 note on/off pairs per block, and 32 voices with the chunk tasks on an own pool of 1, 2, 3 and 7 workers.
- `rt` executor: a block of 8 independent tasks through an own pool at 1, 2, 4 and 8 workers against serial, with empty tasks (the fork-join cost alone) and with tasks that each scale a 2 x 512 buffer.
- `graph` wide plans: 8 chains of 32 delay nodes and 32 chains of 8 through `Runtime::process` serially and with 1, 2, 4 and 8 workers.
- `dsp` FFT: the real transform at 256, 1024 (forward and inverse), 4096 and 16384 points and the complex transform at 1024 (M12: the fused-pass vector kernels).
- `spectral`: the STFT round trip per hop at 256, 1024 and 4096 points (hop a quarter), the phase vocoder per frame at 1024 and 4096 (plain and phase-locked), and the oscillator bank with 64 partials per hop of 256; the budget column is one channel's share of realtime.
- `examples/spectral_freeze`: the whole product at 2 x 512 frames live (the identity through the STFT), frozen and frozen with a pitch shift.
- `grains`: the engine holding a steady cloud of ~1 000 grains (Linear, Hermite4, Sinc8) and ~4 000 grains (Hermite4) through one stereo block of 2 x 512 frames — ns per item-frame is one grain for one frame, the grains-per-core figure — the 4 000-grain cloud serially and with 2, 4 and 8 workers, and the scheduler alone with sixteen dense streams per 32-frame tick.
- `examples/granular_sketch`: the whole product at 2 x 512 frames with a light cloud, a dense one (~200 grains) and the dense one frozen.
- `conv`: mono responses of 4 096, 32 768 and 262 144 taps and a true-stereo 32 768-tap matrix per block of 2 x 512, and the true-stereo 262 144-tap matrix serially and with 2 and 4 workers; the p99 column is the block in which the largest level completes a chunk. That reading holds because these rows run at batch 1 with thousands of samples (1 949 to 8 981 in the Release baseline), so their p99 is over single blocks.
- `graph`: plan execution of 1 000 pass-through nodes (pure dispatch), 1, 100 and 1 000 in-place gain nodes and 100 delay nodes at 2 x 512 frames, a waveshaper at 1x and inside 2x and 4x oversample groups, compile time of a 100-node chain, a full swap cycle (compile, publish, adopt with 100 state blocks, reclaim) and the idle `beginBlock`/`endBlock` pair.
- `params`: rendering lanes for a 256-parameter table at 512 frames with a 32-frame control interval: all inactive, 32 smoothing, 32 receiving host points, all 256 modulated at every tick; plus expanding one lane to 512 samples; and `Pipeline::publishSnapshot` for a table of 0, 256 and 1 024 parameters, the last again with a thread that takes every snapshot the moment it lands.
- `ui/paint`: coverage rasterisation of a 64 px circle and a 48 px stroked knob arc, a 3 840-point waveform stroked over 3 840 × 400 px, and recording 1 000 commands into a display list.
- `ui/text`: shaping a 36-character label, rasterising one 13 px glyph, laying out a line into a glyph run.
- `ui/widgets`: whole frames of a realistic editor (a grid of panels with knobs, labels, toggles and meters) at 4K static and animated and at 1080p animated, plus the scene side alone (layout and recording).
- `ui/gpu`: whole frames on the platform's hardware backend including GPU completion: 288 widget cells at 4K static and animated, 72 cells at 1080p, and the CPU build-and-submit of the static 4K frame. The adapter name is printed with the results; on this laptop it is the integrated Intel GPU, which is what a plugin window gets by default.

### Devices and standalone (M7, Release, quiet machine)

| Benchmark | Median | Notes |
|---|---|---|
| `devices_null_stream_callback_2x512` | 134 ns | what a stream adds around `render`: zeroing 2 × 512, the realtime scope, statistics; 0 allocations in Guarded |
| `devices_manager_find_by_name` | 38 ns | case-insensitive name fragment over one device |
| `standalone_render_gain_2x512` | 442 ns | the adapter's block assembly plus `Instance::process` of the gain model (353 ns bare): about 90 ns of adapter cost; 0 allocations |
| `standalone_midi_64_messages_to_events` | 1.9 µs | 64 queued messages parsed, decoded and pushed, then a block rendered: about 30 ns per message |

## Planned

SIMD-dispatched DSP kernels against the M3 scalar numbers (M4), voices and modulation connections per core (M9), grains per core (M12), per-target comparisons in CI on a dedicated runner.
