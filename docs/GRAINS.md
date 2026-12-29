# Grain engine

The `grains` module (Ring 3) is the port with adaptation of Substrate's granular engine
(ADR-0017): a structure-of-arrays pool, a scheduler whose every decision is a function of
absolute positions, a seed and the controls, a partitioned renderer whose partitions are the
tasks of the M10 executor, and an engine that composes them behind one block loop.
`examples/granular_sketch` is the product that exercises it end to end (CLAP, VST3, standalone).

## 1. Capacities and controls

`Config` holds capacities fixed at `prepare()` (`maxGrains`, `maxStreams`, `maxSources`,
`outputChannels`, the interpolation policy, `grainsPerPartition`, `maxBirthsPerStreamPerTick`),
so every allocation the audio thread touches is sized before it runs. `Controls` (output gain,
steal policy, the active-grain ceiling) and `StreamControls` (trigger mode and rate, position
mode, region, spray, size, pitch, direction, window, gain, pan, and the `Random` companions
that randomise a field per grain) are plain values in DSP units set once per control tick: the
engine knows nothing about parameters, so any product can drive it and a test needs three lines.

## 2. The pool

`GrainPool` keeps every grain field in its own array (position and increment as doubles, age,
length, window phase increment, amplitude and pan start/end, window index, source, stream,
flags; cold: sequence, source version, birth and death frames). The scheduler is the only thing
that allocates or frees a slot; the renderer advances position and age and sets the Dead flag.
A birth takes the lowest free slot (a bitmap; M21), so live grains cluster at the low end of
the pool, and the pool keeps `activeBound()`, one past its highest active slot: the harvest
and the renderer's partitions stop there, so a pool sized for thousands costs nothing for the
slots above its cloud (the sketch with no grains went from 96 us to 5 us per block, its light
cloud from 114 us to 23 us). Both depend only on the free set, which the harvest below keeps
independent of the block plan.
Slots are freed by absolute position (`harvestBefore`, quantised to the control grid), never by
"whatever finished since we last looked": in a saturated pool the active count decides when
stealing fires and which grain it takes, and that must not depend on the host's block sizes.
Sequence numbers never repeat, so every tie-break is deterministic.

## 3. Sources

A `SourceView` is what a grain reads: guard-padded linear memory (`grains::Sample`, whose
channels are padded with `dsp::interp::kMaxGuardFrames` zero frames on both sides so every
policy may read it) or a power-of-two ring (`grains::LiveRing`, written while the engine runs).
The product sets the views for the block through `GrainEngine::sources()`. Views carry a
version; a grain records the version it was born against and fades out over one segment when
the slot changed under it, so grains never touch reclaimed memory.

A ring view also carries `headFrame`, the engine frame its write head corresponds to. A birth in
`PositionMode::BehindWriteHead` reads `position` seconds behind the head *as it stood at the
birth frame*, `writeHead - (headFrame - birth)`: the scheduler runs once per segment, and the
segment's end is wherever the host cut the block, so measuring from the head at the segment end
would move the grain with the block plan (the first sketch did, and the partition test caught
it). A frozen ring keeps an old `headFrame`, so its head is not rewound and the cloud reads the
snapshot as it is.

## 4. The scheduler

Per segment of the control grid, for each stream: pending gate and trigger events are placed at
their exact frames; the automatic generator emits the births whose absolute frame falls inside
the segment (`Density`: a fractional grid of `sampleRate / density` frames with a per-birth
jitter; `Rate`: strictly periodic; `External`: triggers only); a lane arms its schedule at the
frame it becomes active or its gate opens, so a note-on spawns its first grain on the note's
own sample. Births across lanes are spawned in ascending frame order (ties by lane), which is
what makes slot assignment and sequence numbers identical whether a period arrives as one
segment or several. A lane may spawn at most `maxBirthsPerStreamPerTick` per control period;
beyond that the schedule skips to the end of the period, so the drop is block-size invariant.

Every random quantity is `dsp::Rng::derive(seed, streamId, birthIndex, purpose)` with a frozen
`RandomPurpose` per field (position, size, pitch, window shape, gain, pan, direction, trigger
jitter, two reserved), so changing the pitch randomisation cannot move the grains that exist and
adding a field later cannot either. `GrainParams::increment` is the full playback rate
(`2^(semitones / 12) × sampleRateRatio`, negated for a reversed grain, which starts at the far
end of the span a forward grain would have covered); the length is clamped to 2^23 frames so a
float age always reaches it; the death frame is the birth plus `ceil(length)`, the frame the
renderer stops on.

Stealing (`Oldest`, `Newest`, `Quietest`, `RefuseNew`) is deterministic; `Quietest` estimates a
grain's window value from the birth frame being placed, not from the pool's age, which the
renderer advances only at segment boundaries.

## 5. The renderer and the engine

`Renderer` renders the pool in partitions of `grainsPerPartition` grains into per-partition
stereo accumulators and reduces them in ascending partition order, so the output is bit-identical
however the partitions are divided among threads. Per grain per frame: window phase from the
age, the window value from `dsp::WindowBank`'s table (the index resolved at birth), amplitude and
pan interpolated over the grain's life through a constant-power pan table, one or two source
reads through the interpolation policy chosen once per partition (`Linear`, `Hermite4`,
`Sinc8`, `Sinc16` from `dsp::interp`), pitch glide as an increment ramp. Read positions are
clamped into the source and gated to silence outside it; every value from the pool is sanitised
(NaN, magnitudes, ages) before the arithmetic. A grain renders exactly `ceil(length - age)`
more frames and is then Dead.

A grain that reads faster than its source is decimated with no lowpass in front. That is any
increment above 1: pitch above unison on a source at the engine's rate, a glide that climbs past
it, or a source recorded above the engine's rate, even at unison - at any pitch that keeps
`2^(semitones / 12) × sampleRateRatio` above 1, since `SourceView::sampleRateRatio` is folded into
the increment (a 96 kHz source on a 48 kHz engine played an octave down reads at exactly 1). Every policy reads through one kernel built for the source's own
band (the sinc tables have their cutoff at the source Nyquist) and the same kernel serves every
increment, so a source component above `sourceRate / (2 × |increment|)` Hz, `sourceRate` being
the rate the source was recorded at (equivalently `engineRate / (2 × 2^(semitones / 12))`), lands
above the output Nyquist and folds back into the band. The policy only decides how much of it
arrives. Its accuracy is how closely it reconstructs the source between frames, and read faster
than 1x that reconstruction already contains the fold, so the more accurate the policy the louder
the fold: Sinc16, the most accurate in the error table of `keel/dsp/sinc_table.hpp`, passes the
most, and Linear the least. Nor does a higher pitch make it quieter: at an
integer increment from a whole-frame start every read lands on a stored frame, which every policy
returns exactly (the integer-position cases in `keel/dsp/tests/catch/interpolation_test.cpp`), so
the grain is the source taken one frame in every `increment` and the fold arrives at the source's
own level. A product that pitches bright material up band-limits the source itself: a fixed
`Sample` off the audio thread (a `dsp::RateConverter` pass to a lower rate, with `sampleRateRatio`
set to match, is one way), a ring on its input before it is written. The renderer builds its sinc
tables at the source Nyquist and takes no cutoff. Substrate's design stated this limit
(`legacy/substrate/docs/architecture/09-granular-engine-design.md`, the renderer's rules) and
`sinc_table.hpp` keeps it for the kernels; the port had left it off this page.

Two paths render a partition. The scalar loop (one grain, all its frames) is the reference.
The batched path (M20, `Config::batchGrains`, on by default for every policy; the sinc
editions arrived in M29) renders eight consecutive pool slots at a time through per-target
kernels (`keel/grains/src/kernels/grain_kernels.cpp`, compiled once per instruction set like
the audio kernels): one slot per lane, an empty or finished slot a silent lane, positions
advanced in double lanes, the window and pan tables and the source taps read by gathers, each
lane from its own source (a ring lane masks every tap index, a linear lane clamps and gates),
the same arithmetic in the same order per lane, each lane carrying its frames as a start and an
end within the call so a grain born inside the segment begins on its own frame. The two paths
agree to rounding (the test's worst relative difference is 2.1e-7 over 200 grains of both source
kinds, both directions, glides, fades, mid-segment births and NaN) and write back the same
positions and ages. The sinc editions follow `SincPolicy::readWrapped` lane by lane: the fraction
times the oversample in double gives each lane its row and residual, the two rows are gathered
from the renderer's table (the batch carries `row(0)` and the oversample), dotted with the taps in
ascending order and blended by the residual, a stereo lane's channels sharing the rows; a silent
lane sits eight frames into its zero source so sixteen taps stay inside it. Lanes are slots, so the
order in which contributions are summed depends on nothing the host decides and the output
stays independent of the block plan and of the worker count; a first version that packed live
grains as they came let a grain that died mid-segment hold its lane to the segment's end, and
the block-plan test caught the difference. A batch whose lanes all read mono sources gathers
its taps once. A batch with three live lanes or fewer runs the kernel's sparse edition: the same
arithmetic one live lane at a time in scalar code and the same horizontal sum, bit-identical to
the lanes on that target (tested), which is what allows the choice to depend on a count that a
block boundary can change. Batched and scalar renders, like renders on different dispatch
targets, differ within tolerance (ADR-0004, RS-12); a product that needs one fixed answer turns
batching off.

`GrainEngine::process(view, position, workers, rt, budget)` walks the block on the control grid
and per segment: latches the tick's controls (never mid-period), dispatches the queued events,
harvests, ticks the scheduler, then renders the segment once: every grain, newborns included,
starts at its own frame inside the renderer (its `GrainParams::birthFrame` against the segment's
position, silent and unaged before it), so a segment costs one pass per partition however many
births it holds. Until M21 the engine split the segment at every birth, which at 4 000 grains
cost more than the rendering (section 7). The output gain ramps from the
previous tick's value across the control period, positioned against the period. With a
`WorkerSource` (docs/MULTICORE.md) the partitions run as the tasks of one `rt::TaskSet` through
the engine's `rt::Executor` and the reduction follows; an abandoned job renders silence for that
segment (the M10 rule), and what follows it is below. `publishSnapshot()` hands a decimated cloud
to a UI through an `rt::Mailbox`.

**A job that does not complete.** An abandoned job can outlive its segment: a participant the
operating system preempted inside a partition comes back after the audio thread has given the job
up and moved on. Until 2026-10-02 the engine harvested, spawned and rendered into the pool for the
next segments while that participant was still writing positions, ages and flags into it, so a job
could age grains spawned after it had been given up; a deterministic reproduction against that
engine recorded nine grains spawned and six rendered by the audio thread while the job held the
pool, then eleven grains written by the job, five of them spawned after it was given up. What
happens now:

- *The pool belongs to the job until its last participant leaves* (`rt::TaskSet::busy`), and so do
  the partitions' accumulators and the job's own copy of the source views, taken from `sources()`
  when the job starts, so the product can set its next block's views meanwhile. Until then every
  segment is silent and the engine touches none of them: no harvest, no birth and no render, on the
  parallel path and the serial one alike. The scheduler still runs over the segment
  (`Scheduler::skip`: its events and gates, the trigger schedule and the birth counters, exactly as
  `tick` would) and spawns nothing, so births resume on the absolute grid with the randomness an
  uninterrupted engine gives them; the births it passed over are counted as dropped.
  `publishSnapshot()` publishes nothing until the pool has been taken back, and `prepare()`
  refuses with `Busy` instead of freeing memory a worker may touch. Since the engine never starts a
  job while a late one is busy, a job the executor skips can only be a completed job's participant
  still on its way out of the set, with no task left to run: that segment renders on the audio
  thread, and no grain misses it.
- *A partition stops once its job is given up* (`TaskSet::abandoned`, checked before every grain of
  the scalar loop and every batch of the batched one), so a participant that comes back late writes
  no further grain and reads no further source than the batch it was in. It could have finished its
  partition and left every grain on schedule; it does not, because it would then go on reading
  source memory for as long as that took, after its job's block is over.
- *At the first segment after the last participant left, the engine takes the pool back* and
  retires every grain that missed one of its frames. `GrainPool::harvestMissed` reads that exactly:
  a grain rendered on every frame since its birth has an age equal to the frames since it, and one
  the job never reached, or alive through a held segment, does not. Every other grain plays on
  with the position, age and samples an uninterrupted engine gives it, to the bit: a grain sounds
  on its own frames or not at all. What can differ is when a grain ends once the pool is at its
  active limit, because stealing counts the active grains and the retired ones are gone, so later
  births steal less or take another victim. A job given up when each of its unfinished partitions
  was already past its last check costs its segment and nothing more, and a stall that holds the
  pool through later segments retires the whole cloud, which grows back on the grid. A `reset()`
  that arrives in between resets the lanes at once and clears the pool when the job lets go.
- *Source memory.* A late participant may still read the memory behind the views its job was given
  after `process()` has returned. A product that frees or reuses that memory waits until
  `jobInFlight()` is false (no worker inside the job or dispatched to it and not yet gone), and
  releases or destroys the engine only then; `release()` asserts it in Guarded builds before it
  frees anything. A ring the product writes every block is the one access left unordered: the
  participant finishes the batch it was in, reading the ring while the product may be writing it,
  into an accumulator nobody reads.

`GrainEngine::stats()` counts the held segments, the reclaims and the retired grains; the executor
counts the jobs. The tests impose each order through a worker source rather than through timing,
and resume a late participant at the start of a task body, so its check there is what they prove.
Two parts are argued from the code instead, because no test can put a participant where they act:
the job's copy of the source views, which matters to a participant preempted in the middle of a
batch, and the rendering of a skipped segment, which needs a participant that has finished its
last task and not yet left the set.

Inherited limit, measured in Substrate: a birth that steals kills the victim at the segment
start, so a stolen grain's tail can differ between block plans; every scheduling decision stays
plan-invariant. Products that need exact tails keep the active count below the limit.

## 6. The granular sketch example

`examples/granular_sketch`: an effect with `sketch.density`, `sketch.size`, `sketch.pitch`,
`sketch.pitchRandom`, `sketch.spray`, `sketch.delay` (seconds behind the live head),
`sketch.reverse`, `sketch.window`, `sketch.shape`, `sketch.panRandom`, `sketch.freeze`,
`sketch.mix` and `sketch.gain`. The input is written into a 4 s ring per control-grid segment,
one stream reads a cloud behind the head, and the dry path is read back from the ring, so the
product works in place without a copy. `freeze` stops writing the ring: the cloud keeps reading
the held seconds. Stream controls are read on the absolute control grid, so a render is
bit-identical under fixed, random and pathological block plans and in place (tests), and
`keel-render --validate` passes. `sketch.pitch` reaches +24 st and `sketch.pitchRandom` adds up
to 12 st either way, so a grain can read the ring eight frames per output frame, and at the top
of that range input above `sampleRate / 16` folds back (section 5; the sketch reads with
Hermite4).

## 7. Costs and tests

Measured (Release, MSVC, Raptor Lake, the runner pinned to the performance cores; stereo blocks of
2 x 512 frames; docs/BENCHMARKS.md and STATE.md hold the rows): ~1 000 grains Hermite4 batched
1.89 ms (3.69 ns per grain-frame) against the scalar loop's 4.16 ms (8.11 ns), 2.2x; Linear
batched 1.57 ms; Sinc8 batched 3.37 ms (6.6 ns per grain-frame) against the scalar loop's 5.94 ms (11.6 ns), 1.8x, and Sinc16 batched 5.16 ms (10.1 ns) against 10.29 ms (20.1 ns), 2.0x (M29; the Sinc8 scalar row read 6.32 ms in M21); ~4 000 grains Hermite4 serial 7.5 ms, 2 workers 2.9 ms,
4 workers 2.1 ms, 8 workers 1.5 ms (4.9x); the scheduler's sixteen dense streams per tick 1.0 us;
the sketch product per block: no grains 5.5 us, the light cloud 23 us, the dense cloud 492 us
(before M21: 96 us, 114 us and 557 us; the light cloud's pre-M20 row read 65 us).
Grains per core at 48 kHz and 512 frames is 1 / (ns per grain-frame x 48 000): about 5 600 for
batched Hermite4 (the roadmap's 20 000 stays a target). Two costs the history shows. Until M21
the engine split every segment at each birth frame (about 170 births per block at 4 000 grains),
so a partition rendered in slices of a few frames and the batch's fixed cost dominated: the
4 000-grain block took 16.1 ms serial and 5.3 ms with 4 workers; starting each grain at its own
frame inside one pass per partition halved the serial time and let the workers scale; a pool's
empty slots then cost the sketch more than its grains until the active bound (section 2). And an
unpinned run may land on an efficiency core, where the batched kernel is 3.4x slower (the scalar
loop 2x), which is why the benchmark runner pins itself (docs/BENCHMARKS.md). Every path runs
with zero allocations in Guarded.

Tests: `keel/grains/tests/grains_test.cpp` (pool lifetime, births on the absolute grid under every
split, derived randomness reproducible and purpose-stable, gates arming at their frame, the steal
policies, exact grain lengths, windows and pans, a grain born inside a segment starting on its own
frame in both paths, reversed grains and bounds, the ring, block-plan and worker-count invariance,
the gain ramp, the snapshot, the batched path of every policy against the scalar loop on every
compiled target, the sparse edition of every policy bit-identical to the lanes, realtime safety, and
a job given up while a participant holds its partitions, imposed through a worker source rather than
timing: the engine off the pool until the job lets go and the late partitions touching nothing, the
grains that missed frames retired and the rest playing on bit for bit on both paths, the grains
born after a held stall an uninterrupted engine's to the bit, a reset while the job holds the
pool) and the sketch's product tests.

## 8. Not yet

Tempo-synced triggers (the transport is available to a product, not to the engine), feedback
and external ring sources as engine-owned objects, per-grain filters (the reserved purpose),
the spectral-grain hook into `spectral`, `MultiEngine` sends, a band-limited read for grains
that read faster than 1x (section 5).
