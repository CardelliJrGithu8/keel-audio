# ADR-0035 — Blend streamed loop tails with their heads before pitch conversion

Status: accepted (M56-B3, 2026-09-12). Experimental since the review of 2026-09-14.

## Context and decision

The native and fixed-pitch samplers need an optional seam treatment with explicit timing,
storage and cache-miss rules. Append `Region::loopCrossfadeFrames`, default zero. Nonzero X
requires a loop whose length L is at least 2X. Reject invalid preparation transactionally.
An overlap does not need rate conversion enabled.

Read the last X frames together with the first X frames. At overlap offset i, use
`alpha = float(i + 1) / float(X)` and `(1-alpha)*tail + alpha*head` per channel. This linear
blend is bounded by the two finite input values apart from rounding. It avoids a coherent-signal
gain increase from an equal-power curve; uncorrelated or opposing signals can lose level.
The last overlap frame uses the head completely. Length one is allowed but gives no useful
general smoothing guarantee.

The first pass starts at begin. At end, resume at begin+X, so subsequent periods contain L-X
source frames. Reject overlaps longer than half the region to keep the overlap and its head
disjoint. Keeping an L-frame period would require another source transition or a different
time mapping; that is outside this API. Report the main branch's next audible cursor and the
existing rational fraction. A seek into the overlap immediately blends at that offset, then
follows the same resume rule; it still resets FIR history and preserves envelope age/identity.

Blend the source sequence before SRC. FIR history and rational phase continue over the blended
wrap. Events, attack and release remain in output frames. Crossfade zero retains the original
samples and allocates no additional dynamic storage. Retrigger, steal, choke, seek and initial
attack policies are unchanged; no universal click-free or seamless phase claim is made.

## Storage, servicing and realtime work

If any region enables overlap, prepare one shared 256-frame planar float buffer for its head,
independent of voice count and X. Include its complete Buffer footprint in `maxScratchBytes`
and `bufferBytes()`. Keep the existing budgets for SRC plans/states and cache storage. Preparation
temporarily owns both old and replacement allocations, as before.

Split each crossfaded source read at the overlap boundary and both physical page boundaries,
at most 256 frames per chunk. Copy the tail into existing scratch before reading the head.
The worker may publish between branch reads, but each branch is a whole hit or miss; no page
pointer escapes. Offline mode can therefore service and reuse a single cache slot for both
branches. The realtime path still reads ready pages or zeros, queues requests and never waits.

`prefetch` includes both branches and at most one complete repeating period after the initial
range. It returns false if any page request is refused; short cache capacity remains the caller's
responsibility. It does not prefetch every repetition of the same physical range.

`missingSourceFrames` counts both physical source reads, including FIR lookahead. Count their
union once in native `missingVoiceFrames` and in the existing SRC missing-prefix history. Both
missing branches can double the source count without doubling the affected voice-frame count.
Counts remain conservative at zero-weight endpoints and silent envelopes. The available branch
can still contribute audio; newly loaded pages do not repair previously fed filter history.

No new thread, synchronization primitive, dependency or file format is introduced. Ownership
remains one audio owner and one serialized worker; offline mode exclusively owns both roles.

## Evidence and limits

The resident source reference covers native/mixed rates, source increments 1/8..8, stereo,
one-frame overlaps, half-length overlaps, overlaps larger than scratch, block replays and seek
cursors. Additional tests exercise partial misses, prefetch of the secondary page, filtered
missing history, recovery, envelope/event timing, processor callbacks and exact storage budgets.
Replacing the head contribution with the tail makes both seam-reduction assertions fail.

The installed pitched renderer exposes the overlap and verifies its shortened period with a
short stereo ramp. Warm-cache benchmarks include native/pitched one/eight-voice comparisons.
See [STREAM_SAMPLER.md](../STREAM_SAMPLER.md) and
[research records](../../benchmarks/research/crossfade-2026-09-12/README.md) for results and limits.

The appended field changes Region's layout: rebuild SDK consumers. No persisted-state,
parameter or plugin identity changes. Live asset retirement, automated pitch, retrigger/steal
crossfades and real-DAW instrument acceptance remain separate work.
