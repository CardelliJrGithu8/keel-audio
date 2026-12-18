# ADR-0020: Partitioned convolution scheduling

Status: Accepted (2026-09-05)

## Context

M13 brings the convolution engine (docs/CONVOLUTION.md). A long impulse response cannot be
convolved directly at realtime cost, uniform frequency-domain partitioning costs a latency of
one partition, and non-uniform partitioning trades latency for a spiky load that the multicore
executor of M10 can carry. The decisions were where the latency goes, how the levels are timed
against the executor's "a job completes inside the block" rule, and how responses change.

## Options

Latency:

- **A. Uniform partitions of the host block size**: one FFT size, a latency of one block,
  the cheapest per frame. The latency changes with the host's block size and the output would
  depend on the block plan unless a fixed internal block is buffered (then latency = that block).
- **B. A direct time-domain head plus non-uniform frequency-domain levels**: zero latency, the
  head costs `head` multiply-adds per frame per channel pair, the levels grow by four so the
  number of levels stays small, and everything is a function of absolute input positions.

Level timing:

- **A. Synchronous**: a level's chunk job runs the moment its chunk completes, inside that
  block, as one executor task. Requires every level's first partition at an impulse offset of
  at least its own size, which the scheme guarantees. The largest level's block is the spiky
  one; workers spread the levels but not the spike of one level.
- **B. A block ahead**: a level started one chunk late (offset at least twice its size) could
  run across several blocks on a worker. That is exactly what the M10 executor forbids (a job
  completes inside its block or the block is abandoned), so it needs a second job kind that
  outlives a block, with its own abandonment story.

Response change:

- **A. Swap the pointer**: the new response applies to the whole input history; the head
  switches at once, each level within one chunk (its contribution is written ahead).
- **B. Crossfade inside the engine**: two delay lines per level for the crossfade duration,
  doubling the cost during a swap; cleaner for products that change responses while playing.

## Decision

Latency B, timing A, response change A. The scheme leaves the room for timing B (a level's
offset is its size, and doubling it would allow the one-chunk delay); products that need a
seamless change crossfade two engines (the dry/wet mix is theirs as well).

## Consequences

- Every path is zero-latency and bit-identical under every block plan and worker count; the
  tests pin both with an 18 000-tap response.
- The load has a period: a block every `size` frames carries that level's transform and its
  multiply-accumulate over all its partitions. The benchmark's p99 column shows it; the median
  is the ordinary block. Block-ahead scheduling is the deferred improvement.
- A response object is immutable once built and shared read-only across tasks, so the
  multiply-accumulate reads it without synchronisation; the duplicated spectrum layout doubles
  its memory (two floats per bin per array) for a branch-free vector kernel.
