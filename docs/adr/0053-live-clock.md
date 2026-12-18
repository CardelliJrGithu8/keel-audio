# ADR-0053 — Live external streams: the framework maps each live block onto the machine's clock, and models never read one

Status: accepted (2026-10-03). Asked by Virtual Theremin (its `products/theremin/docs/KEEL_AUDIT.md` §5.2,
on branch `work/theremin`), which left the choice between its two proposals to the framework.
Amends: docs/ARCHITECTURE.md P5 (a clarification, below), docs/REALTIME_SAFETY.md RS-2 and RS-4,
the block contract (`keel/processor/block.hpp`).

## Context

**The product.** The Virtual Theremin is played by a webcam. A companion process tracks the hands with
MediaPipe and publishes timestamped frames into named shared memory, 30 to 60 a second. Each frame carries
its capture time on QueryPerformanceCounter's clock, which every process on the machine shares. The owner's
brief asks for no stepping caused by the camera's frame rate.

**What the product had.** Its 0.3.0 built Option B of its architecture note (`ARCHITECTURE.md` §7). The
plug-in's Control side reads the frames and moves two parameters through the ControlBridge. The host
records them as automation. It works, and it steps:
- the edits land at control ticks, about 30 a second;
- the camera's rate reaches the sound as a staircase (EXP-T001: 8.7 to 30 cents RMS on a fast glide).

The cure the research found (`SYNTHESIS.md` §L) has three parts:
- the audio thread reads the frames itself (one bounded seqlock attempt, keeping the previous frame on a
  lost race);
- it plays each frame at a fixed delay behind its capture time;
- it interpolates per sample.

**What Keel had.**
- RS-2 forbids reading wall-clock time to affect output.
- P5 says everything is offline-renderable.
- `Block` carries no time, and nothing told a model where a block sits on the machine's clock.
- RS-4 admits only Keel's own primitives between roles.
- The one precedent was the standalone host's MIDI input. It stamps each message's arrival against the
  device callback's start, unfiltered.

**The research's finding about raw times** (`SYNTHESIS.md` §L, KNOWN).
- A block-start reading carries the callback's wake jitter, and under prefetch it runs ahead of playback.
  So a map from samples to the clock has to be filtered.
- Block::position jumps at a locate, so the map must count its own frames.
- Applying each frame at a fixed delay behind its capture gave bit-identical output across block sizes in
  simulation, offline and in a render harness.
- Live output also depends on the device's output latency, so it cannot be bit-identical across buffer
  sizes in any design.

## Options

- **A, as asked:** a raw block-start time on the QPC clock in `Block` or `rt::Realtime`. RS-2 would admit
  it for a live external source whose output is recorded elsewhere, and a model would ignore it under
  `FlagOffline`.
  - The smallest change.
  - But every model would filter its own jitter. Offline safety would rest on each model checking a flag.
- **B, as asked:** a Keel-owned live-control inbox. The model registers a source, and the adapter stamps
  its frames into the block's events at positions it computes from its own clock map.
  - It keeps the clock out of products.
  - But the frames are the product's own (presence, epochs, landmarks), so the inbox would need a generic
    payload, plus a queue for frames due in later blocks.
  - A model that receives a frame only at its position can ramp after it but cannot interpolate towards
    the next one without being handed it early. Handing it early is a map by another name.
- **C (chosen): A, with the clock kept in the framework.**
  - The Instance gives each live block a filtered line from its own stream of frames to the machine's
    monotonic clock.
  - That line is absent, by construction, whenever the block is not processed live.
  - The model places its stream's samples by the line and interpolates as it likes.

## Decision

**`Block::live`** is a `const processor::LiveClock*` (`keel/processor/live_clock.hpp`).

- **The stream.** The line maps the instance's stream onto `base::monotonicNanos`. The stream is every frame
  the instance processed since it was activated, counted without locates and loops. A block holds stream
  frames `[live->frame, live->frame + frames)`.
- **Using it.** `frameAt(nanos)` gives a fractional stream frame and `nanosAt(frame)` a time.
  - `epoch` changes, on the very block where it happens, whenever the line restarts.
  - `epochFrame` says where the current epoch began.
  - A sample captured at time *t*, played after the model's fixed delay *d*, is due at `frameAt(t + d)`.
- **Who draws the line.** The Instance, from the time the block's realtime scope started
  (`rt::Realtime::startNanos`). That is the reading RS-10 already takes for the block's timing, so nothing
  reads the clock twice.
- **The filter.** `LiveClockFilter` is a second-order delay-locked loop (Adriaensen 2005), written per
  frame so blocks of any size may follow each other.
  - Bandwidth: 1 Hz.
  - A late callback moves the line no more than a block-late one does.
  - The slope stays within 1 % of nominal.
  - It restarts after a block 50 ms or two blocks' length off the line, and at activation and reset.
- **Null whenever the block is not processed live:** `FlagOffline` or `FlagPrefetch`. Those blocks are not
  heard when they run. The filter restarts after them, so the next live block begins a new epoch.
- **For tests and harnesses only:** `Instance::fixLiveClock(line)` gives every block that exact line, with a
  fixed anchor, whatever its flags. `render::RenderOptions::liveClock` does the same for one render. Then a
  position computed in any block is the same position, and a stream placed by it renders bit-identically
  under every block plan. A filtered line cannot promise that.

**The rules, amended.**

- **RS-2.** "Reading wall-clock time to affect output" stays forbidden to models: a model never reads a
  clock. The one time it may act on is `Block::live`, and only to place a live external stream by the times
  its samples were captured.
- **P5.** "Everything is offline-renderable" holds by construction: offline the line does not exist. A
  product that plays a live stream records what it played, as automation or as its own state, and plays
  that record when the line is null.
- **RS-4.** A product may read a live stream written by another process on the audio thread through
  shared memory it mapped and pre-faulted on Control. Each read is one bounded seqlock attempt that keeps
  the previous frame when it loses the race: no retry, no wait, and every word copied by a relaxed atomic
  access. That is the pattern of `params::ValueStore`, which Keel's own role crossing already uses. Under
  the Promotion rule the primitive stays the product's until a second product needs it.

The fixed delay, the interpolator, a late frame's treatment and the product's watchdog belong to the
product. Its own research sizes them (`SYNTHESIS.md` §7 experiments 11 and 13).

## Consequences

- **What a model has to do.** A model that plays a live stream:
  - reads it once per block;
  - places each new frame at `live->frameAt(capture + delay)`;
  - interpolates per sample;
  - drops its history when `epoch` changes;
  - plays its recorded automation whenever `live` is null.

  Models that do none of this are unaffected.
- **The delay has to cover the block.** It must exceed:
  - the stream's publication latency;
  - its frame interval;
  - the longest block the host may send. A frame needed late in a block must already have been published
    when that block started.

  Live, the device's output latency adds to what the player hears, as it does for every live input.
- **What every block costs.** The filter's update is a dozen floating-point operations per block, and a
  null pointer offline. It runs whether or not the model reads the line.
- **Adapters need nothing new.** VST3, CLAP, the standalone host and keel::render already open a realtime
  scope per block. The Instance does the rest.
- **The standalone host's MIDI** still uses its own unfiltered stamp. Moving it onto the line is M55-A's.

## Measured (2026-10-03, `keel/processor/tests/live_clock_test.cpp`, MSVC Guarded)

- **Callback jitter.** 64-frame blocks at 48 kHz, each late by 0 to 1.5 ms, and one in 97 by a further 8 ms.
  - The raw starts' 433 µs RMS became 38 µs RMS on the line.
  - The line held within 0.3 ms end to end over 17 seconds.
  - Its constant offset of 0.77 ms is the callbacks' mean lateness, which a fixed delay absorbs.
- **Blocks of any size.** Sizes from 1 to 2048 frames, each late by up to 1 ms, gave 125 µs RMS. Long blocks give
  the loop few, heavy updates.
- **Clock drift.** A device clock 200 ppm fast was followed to within 0.001 ppm, with no lasting time error.
- **One late block on clean timing.** A block 5 ms late bent the slope by 4 ppm. The first version took such a
  difference whole and bent it by about 1050 ppm, which is why the difference the loop takes is limited to four
  times the mean it has seen.
- **Bit-identity.** A camera stream was placed by a fixed line: 30 frames a second, published 15 to 45 ms after
  capture, carrying a 7 Hz vibrato on a glide, at a 150 ms delay, interpolated per sample.
  - **0 of 168,000 samples differ** between blocks of 64, blocks of 2048, and random blocks of 0 to 2048.
  - The same render with the line re-anchored at each block's own start (option A's raw block-start time, rounded
    to the nanosecond) differs in 140,868 samples with blocks of 2048, and 140,797 with random blocks.
- **What it costs.** One `LiveClockFilter::update` took 8.7 ns: the best of 15 rounds of 2 million in a tight
  loop, MSVC `/O2`, on a busy machine. Every instance pays that once per block, whether its model reads the line
  or not: about 2.5 % of the smallest per-block benchmark, `processor_instance_process_gain_2x512` (366 ns),
  and nothing a product's block will notice.
- **Faults, each failing its test.** Nine:
  - a line for offline or prefetched blocks;
  - no restart after them;
  - the stream not advancing;
  - a reset keeping the line;
  - activation keeping the stream's count;
  - the filter taking outliers whole;
  - a gap never restarting the line;
  - the fixed line re-anchored at each block;
  - the token's start time lost. This one first passed every test, because the tests checked the line's shape and
    never its time. The line that restarts at a block is now checked against the clock read around that block.

## Revisit when

- A host offers a timestamp worth more than the scope's own reading: VST3's `systemTime` once its clock is
  known on Windows (`SYNTHESIS.md` 19-E2), or an AU host time on macOS.
- A second product needs the cross-process snapshot ring, or a fixed-delay interpolator. Promote them then.
