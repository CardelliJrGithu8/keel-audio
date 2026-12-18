# Convolution engine

The `conv` module (Ring 3, ADR-0020) is zero-latency partitioned convolution on the M12 FFT
kernels: a direct head in the time domain, then frequency-domain delay lines whose partition
sizes grow by four, every level a task of the M10 executor, impulse responses built off the audio
thread and swapped per block.

## 1. The scheme

`Scheme::standard(head, maxLength, maxPartition)`: a direct head of `head` taps (a power of two,
16..4096), then levels of partition size head, 4 head, 16 head ... (capped at `maxPartition`,
default 16384) with three partitions each; the last level takes the rest. Level k starts where
level k − 1 ends, so its first partition sits at an impulse offset of at least its own size:
`offset_0 = head = size_0`, `offset_1 = 4 head = size_1`, and so on. That is the property the
scheduling rests on (§3). An engine and a response agree when their schemes are equal; the
scheme fixes every allocation at `prepare()`.

## 2. The impulse response

`ImpulseResponse::configure(nrt, scheme, inputs, outputs, length, sampleRate)` then
`setChannel(nrt, input, output, taps)` per channel pair (mono: 1 × 1; true stereo: 2 × 2 with
LL, LR, RL, RR; any matrix up to 64 × 64). The head taps are stored reversed for a forward dot
product; every partition of every level is transformed once (a 2 × size real FFT of the
zero-padded partition) into the duplicated layout the complex multiply-accumulate kernel wants,
(re, re) and (−im, im) per bin. The object is immutable afterwards and may be read by any number
of tasks at once. A product hands it to the audio thread through `rt::Handoff` (docs/REALTIME_SAFETY.md)
and to the convolver through `setImpulseResponse()` per block; `partitionsUsed(level)` says how
many partitions carry taps, so a short response costs what it holds.

## 3. The engine

`Convolver::prepare(nrt, scheme, inputs, outputs, maxFrames)`; `process(in, out, frames,
workers, rt, budget)`. Per block, one `rt::TaskSet` job:

1. **push**: the block's input (staged, never the host buffer) into the head history and every
   level's chunk ring, and the chunks that complete inside the block, at absolute positions:
   a level of size L completes a chunk at every multiple of L of the input count since `reset()`.
2. **level k** (one task per level): per completed chunk, the last 2L input samples of every
   input are transformed and pushed into the level's frequency-domain delay line (one slot per
   partition); per output the delay line is multiplied against the partition spectra of every
   (input, output) pair and accumulated in one pass (`mulAccumulateDup`, vectorised), inverse
   transformed, and the last L samples, the linear convolution of the chunk with the level's
   partitions (overlap-save), are written into the level's output ring at the chunk's start plus
   the level's offset.
3. **head**: the direct convolution of the first `head` taps, a forward dot product per frame
   over a linear copy of the history.
4. **reduce**: the head plus every level's ring, in level order, into the staged output; the
   host buffer is written only after the job completed.

Timing: a level's contribution for the output range [jL + O, jL + O + L) is computed at (j + 1)L,
when the chunk completes; with O ≥ L it is never late, and it is written up to O frames ahead.
So every level runs synchronously inside the block its chunk completes in, the load of a large
level lands in one block every L frames, and the output is a function of absolute input
positions only: bit-identical under every block plan (tested with fixed, mixed and one-frame
plans) and for any worker count (the sums are per level, reduced in level order). Latency is 0:
tap 0 of the response reaches the output in the same frame as its input.

A block the executor abandons or skips is silent and the engine resets itself at the next block
it can (the tail restarts, counted in `stats().resets`); without a realtime token the same tasks
run in sequence on the calling thread. A null response, or one whose scheme or channel count
differs from the engine's, is silence from that block on (counted in `stats().silentBlocks`), and
the engine starts afresh when a response returns (counted in `resets`, once, and only if it had
made sound): nothing convolved before the gap is heard after it. Until 2026-11-11 a response
taken away after sound was not silence - the levels stopped writing and the output rings went on
being read, so the last revolution of each ring repeated for as long as the response stayed away
(a peak of 11.0 where silence was promised, in the test that now guards it) - and a response that
returned was convolved with the input from before the gap. A response swap applies the new response to the
whole input history: the head switches at once and each level within one of its chunks, so a
swap takes up to the largest level's offset to settle; products that want a seamless change
crossfade two engines.

## 4. Costs and tests

docs/BENCHMARKS.md and STATE.md: mono responses of 4 096, 32 768 and 262 144 taps and a
true-stereo 32 768-tap matrix per block of 2 × 512 at 48 kHz, serially and with 2 and 4 workers
(the p99 column is the block in which the largest level completes a chunk). Every path runs with
zero allocations in Guarded. Tests (`keel/conv/tests/conv_test.cpp`): the scheme's offsets and
coverage, exactness against a double-precision direct convolution (2e-4 of the peak over 20 000
frames with a 5 000-tap response) at zero latency, bit-identical output under five block plans
and for 0/1/2/4 workers with an 18 000-tap response, the true-stereo matrix against exact delays
and a response swap, silence for null and mismatched responses with realtime safety, and a
60 000-tap response reproduced from an impulse to 1e-4.

## 5. Not yet

Tail levels scheduled a block ahead on workers (the scheme's offsets leave the room: a level
started one chunk late still lands in time when O ≥ 2L); a crossfaded response swap inside the
engine; a vectorised head (the dot product is scalar); a product built on the engine.
