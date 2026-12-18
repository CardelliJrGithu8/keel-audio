# What publishing the parameter snapshot costs (2026-10-03)

Evidence for "processor, params, render, tools: Instance publishes the parameter snapshot after every block
and flush" (ADR-0007's amendment of 2026-10-03). It was measured on `e8e1ddbb`, the same change before its
rebase onto `0c8c36b` (the control tick and the live clock). The rebase moved no line the publication runs.

## Method

- **Three MSVC 19.44 Release builds**, made from `e8e1ddbb` by the session that wrote the fix:
  - **A:** the commit as it is.
  - **B:** the commit with its two publications, in `Instance::process` and `Instance::flush`, taken out.
  - **copyOld:** the params benchmark with `main`'s copies, a `pushBack` per element in `FixedVector`'s copy
    assignment and in `Pipeline::publishSnapshot`. It measures the copy rewrite on its own.
- **A and B ran at the same time** (`ab_at_once.py`):
  - each pinned to its own performance core, logical processors 4 and 6, swapping cores every round;
  - four rounds, 1.5 s per case, `--no-pin` so that the affinity given is the one held.

  Running both at once puts the machine's load and clock on both alike. Run one after the other on this
  laptop, the same comparison moved 25 to 50 points (2026-10-02).
- **The machine.**
  - The canary `rt_spsc_queue_push_pop` read 1.7 ns before the run; a quiet one reads about 1.5 to 1.6.
  - Ableton Live was not running.
  - The load rose from 0.3 to 0.86 during the run as other sessions started work. `ab-results.json` keeps each
    case's highest load.
  - Read differences of a few percent in the whole-model rows as noise. The cap and gain-model rows kept
    their sign in every round.

## Results

Medians of the four rounds' medians, in nanoseconds per call.

**The instance, with and without the publication:**

| Case | With (A) | Without (B) | A − B |
|---|---:|---:|---:|
| `processor_instance_process_cap_2x32` (1,024 parameters, 32-frame blocks) | 1,250.0 | 103.3 | +1,146.7 |
| `processor_instance_process_cap_2x512` | 1,245.3 | 130.7 | +1,114.6 |
| `processor_instance_flush_cap` | 1,270.3 | 83.8 | +1,186.5 |
| `processor_instance_process_gain_2x32` (the gain model) | 159.8 | 142.4 | +17.4 |
| `processor_instance_process_gain_2x512` | 483.6 | 456.2 | +27.3 |
| `processor_instance_flush_gain` | 97.1 | 85.0 | +12.1 |
| `processor_instance_process_gain_2x512_bypassed` | 1,850.0 | 1,831.2 | +18.8 |

**The copy rewrite, A against copyOld:**

| Case | New copies | Main's copies | Change |
|---|---:|---:|---:|
| `params_publish_snapshot_1024` | 1,375.0 | 3,250.0 | −58 % |
| `params_publish_snapshot_1024_read_eagerly` | 1,362.5 | 3,125.0 | −56 % |
| `params_publish_snapshot_256` | 219.9 | 715.6 | −69 % |
| `params_publish_snapshot_0` | 13.5 | 12.7 | +0.8 ns |

The parameter rendering rows, which the change does not touch, read within −16 % to +5 % of each other.
Each of those rows is a few rounds with one far off, which is this run's noise.

**Whole models, A against B, 512-frame blocks:**
- **The poly synth:** +0.2 % to +2.2 %. Its three-worker row read +12.9 % from one round of 25.9 µs against
  19.5 µs.
- **The reference chain:** −26 % to +0.9 %. The −26 % comes from B's rounds of 11.9 µs, a disturbance.
- **The granular sketch:** −1.0 % to +0.6 %.
- **Spectral freeze:** −0.2 % to 0.
- **EARTHQUAKE:** −21 % to +25 %, both signs. Its 16-voice cases run on workers, and their rounds were as far
  apart as 0.39 and 0.53 ms; there is no consistent direction.

## What it means

- **At the 1,024-parameter cap,** publishing costs about 1.1 µs per block, whatever the block's length: 0.17 %
  of a 32-frame block at 48 kHz.
- **For a model of a few parameters,** it costs 12 to 27 ns per block under this run's load. The quiet run
  below measured 6 to 12.
- **The copy rewrite** makes each publication 2.3 to 3.3 times cheaper than main's copies would have.
- **A whole model** shows no difference beyond its own noise.

**The earlier run.** The session that wrote the fix measured the same builds at about 10:20 the same day, Live
closed: +1,037 ns per 32-frame block at the cap, +6 to +12 ns for the gain model, and the examples and
EARTHQUAKE within their noise. Its scripts were in a scratchpad and are gone, which is why `ab_at_once.py` is
kept here.

## Files

- `ab-results.json`: every round's median per case, A and B, and the highest machine load.
- `ab-results.txt`: the table the run printed.
- `ab_at_once.py`: the runner.

The three builds are in `%LOCALAPPDATA%\keel-build-snapshot\ab-e8e1ddb`, in the Claude app's private
storage, not in git.
