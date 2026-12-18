# ADR-0032 — Share one cache across native-rate sampler voices

Status: accepted (M56-B1 framework and external example slice, 2026-09-12). Experimental since the review of 2026-09-14.

## Context

M56-A1 supplies a strict WAVE range reader and single-reader/single-worker page cache. A usable
sampler needs note identity, independent cursors, loops, envelopes, a bounded mix and a way to
render offline when the simultaneous voice working set exceeds the cache. Resampling quality and
multi-thread page leases are not established; they must not be implied by this first instrument.

## Decision

Add the Ring 3 `sampler` module and `StreamSampler`. A MIDI key selects one immutable region in
one WAVE file. Playback is at the file rate, which must equal the configured output rate. Voices
share one cache on one audio owner and are mixed in ascending slot order. Reuse `voices::Allocator`
for identity, retrigger and deterministic oldest stealing/drop-new policy. Add explicit realtime
annotations to its calls needed by the new module, including its template matching helper.

Process sorted canonical note events at exact sample offsets, including same-frame arrival order
and end-of-block events. Validate the complete event span and output shape before advancing state.
Use per-sample integer envelope ages, not block-dependent gain increments. Loop the selected
region with exclusive end bounds; note-off enters a linear release from the current gain. Choke,
steal and retrigger are hard transitions. Sample-accurate loops are not automatically click-free.

Prepare one aligned scratch buffer reused across voices. No callback allocation, file I/O or wait.
An explicit prefetch pass covers the next configured maximum block, including wrap. Missing pages
produce silence and advance the source/envelope clocks. Report missing voice-frames, errors,
active slots, steals and dropped note-ons. Keep slot indices local to the audio owner; they are not
asynchronous voice handles. Seek changes the source cursor within its region, keeping the envelope.

Use one templated rendering implementation with compile-time live/offline source acquisition.
Offline mode is a separate NonRealtime operation with both live users stopped. It drains pending
requests and services one page at a time before copying that page, so even one cache slot supports
many disjoint cursors. It never retries in an unbounded loop. A render error may leave partial audio
and advanced state; the caller must reject the render and reprepare before retrying (reset() keeps
a failed page cached, so it is not enough - corrected 2026-09-23).

## Consequences

This is a region/drum/loop sampler foundation with an external command-line render example and
installed-SDK checks. It is not a shipping DAW instrument, a pitch-shifting sampler or a new asset
manager. Tuning/expression, MIDI controllers, sustained-pedal behavior and known note length are
not consumed. Existing format adapters can supply canonical notes; raw MIDI must be decoded first.
Regions/files cannot be changed while either user is active. Reprepare is transactional on failure
and stops voices on success. Reset clears voice state without discarding immutable cached pages.

Tests compare native samples and an independent resident score, sample/event/envelope timing,
block plans, loops of one frame, stealing, malformed calls, prefetch/cold-cache behavior, concurrent
worker service, moves, limits and realtime guards. A disabled-loop regression must fail before
acceptance. The example and SDK consumer exercise installed public headers and libraries.

## Revisit when

Add a rate-conversion plan before chromatic playback; add asset jobs/retirement before live file
replacement; add page leases before parallel voice readers. Measure disk deadline distributions
and audible loop/steal transitions with a real product before quality/performance claims. RF64 and
native Mac testing remain separate work. See [STREAM_SAMPLER.md](../STREAM_SAMPLER.md).
