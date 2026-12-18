# ADR-0057: Same-frame linked spectral decisions

Status: Accepted for isolated implementation (2026-10-07)

## Need

Velocity Magnet's EXP-M006 and K-1 ask for decisions that inspect every channel of the same
analysis frame (CAPABILITY_BACKLOG.md row 87). The existing `FrameHandler` cannot express that.
Its proven one-hop-late workaround requires calls no longer than a hop. A linked mask, shared
transient decision or stereo coherence measurement should not depend on that host partition.

## Options

- A: keep the workaround. No extra storage, but one hop of decision delay and constrained calls.
- B: add a distinct `processLinked` entry point with all channels' analysis bins in one callback.
  Scratch costs one bins array per configured channel; frame processing stays serial and bounded.
- C: reorder the existing callback or run channels in parallel. Reordering alone cannot expose
  the same frame together; parallelism needs task lifetimes and a new synchronization contract.

## Decision

B. Ring 3 `spectral` gains `LinkedFrameHandler` and `Stft::processLinked`. The legacy entry point,
callback shape and channel-outer processing stay intact. A distinct name avoids ambiguity for
existing calls passing `{}`. Linked calls push every channel to the same frame boundary, pull
final output, analyse all channels, call the handler once, synthesize all channels, then pull
again. Every output sample is complete at the existing `fftSize - 1` latency.

Configuration allocates contiguous bins storage and a channel-span list. The list is refreshed
from the current object's storage at each linked frame, so implicitly copied or moved engines
never dereference views into another instance. One time-domain scratch frame is reused serially.
The legacy path uses the first bins slice as before. `framesProcessed()` counts channel-frames
under either entry point; there is no extra frame counter, worker, allocation or wait in process.

The callback receives `span<const span<dsp::Complex>>`: channel order is configuration order,
each inner span is DC through Nyquist, and its bins are writable. All analysis is complete before
the callback, and no synthesis begins until it returns. Views and bins are borrowed only for
that call. Callers may use preallocated state shared across channels, updating it once per frame;
partition independence still requires the handler's controls/state changes to follow the signal
timeline rather than the number of process calls. A null handler is the identity.

The new callback function pointer and processing path carry `KEEL_RT`; the bounded `FrameRing`
operations and shared analysis/synthesis helpers are annotated. Legacy callbacks need no new
annotation. Both paths use the same configured rings and may alternate at process-call boundaries.
Same-channel input/output aliasing is supported. Cross-channel overlapping buffers, concurrent or
reentrant use, retaining the views, or lifecycle calls from a callback are outside the contract.
Reset clears histories/counters; refusal leaves both paths inert and writes no output, retaining
the existing failed-precondition diagnostic. No persisted state/schema/identity changes occur.

## Evidence and delivery

Require identity/latency equality with the legacy path; genuinely linked frame decisions across
one-sample, hop, large, mixed/zero and random plans; dual mono, anti-phase and channel-permutation
relations; three channels; a same-frame channel-copy oracle; reset, copy, move, reconfigure,
refusal and native RT checks. Fault controls must show why partition agreement alone is too weak.
Add legacy/linked identity, shared-mask and zero-work benchmark rows. Qualify frozen source with
the four Windows legs, ASAN, installed SDK/header checks and ODR. Timings on a loaded machine
are descriptive only. No new parsing means no parser/fuzz-policy change.

Stable additive source API, compiled/installed by the existing spectral module. Its class layout
changes: rebuild framework and consumers together. An isolated qualified candidate and canonical
Codex-to-Claude handoff precede integration; no product pins or installed bundles change here.
Undo by retaining the previous pin, or reverting this slice and rebuilding on an adopting branch.
