# ADR-0031 — Bounded WAVE ranges and single-reader page ownership

Status: accepted (M56-A1 foundation, 2026-09-11). The page cache is experimental API since the review of 2026-09-14.

## Context

Resident decoding reads an entire file and allocates its decoded length. Larger sampler assets
need bounded range reads, with no file access, allocation or wait in the callback. Windows is the
available native test platform. Multi-voice scheduling and sample-rate conversion remain separate
work; this slice must supply working primitives without promising a complete sampler.

## Decision

Add `audiofile::WaveReader` for strict, seekable RIFF/WAVE PCM/float ranges and `WavePageCache` for
one audio reader and one servicing worker. Reuse the existing sample converter through an audio
view. Extend `base::File` with checked absolute 64-bit seeking. Header traversal reads at most a
40-byte prefix per chunk, seeks over payload, and obeys file/chunk/scratch limits. Accept canonical
full-width extensible formats; reject RF64, truncated containers, ambiguous duplicate chunks and
inconsistent alignment/rates in this initial streaming path. Preserve the resident recovery parser.

Use fixed slots, rather than returned page pointers or an internal thread per stream. An atomic
state transfers each slot: Empty/Ready -> Requested on the reader, Requested -> Loading on the
worker, Loading -> Ready on the worker. Release/acquire publication protects non-atomic metadata
and samples. Only the audio reader chooses replacements and writes absolute page positions; it
never replaces pending/loading slots. Only the worker writes decoded samples and errors. Neither
side accesses worker-owned payload after handing it off. Ready pages remain immutable until the
reader reuses them. There is no pointer lease across `read` calls and no multi-reader guarantee.

Use a bounded reader-owned LRU order for ready-page replacement. A hit in `request` counts as use,
so an offline prefetch batch can retain an existing page while adding others. Round-robin could
evict a page that had just been requested. Pending requests cannot be evicted; full capacity returns
false. `service` makes one bounded pass and decodes at most its requested page count. Disk time
itself remains OS-dependent and occurs only on the worker.

## Consequences

Reads address absolute file frames, so a late response for an older seek can never be mistaken for
the new position. There is no playback cursor, asset replacement, seek cancellation or worker
shutdown protocol inside this class. Products must stop both users before preparation, moves or
destruction. Keep the file immutable. All slots, page audio and conversion scratch are bounded at
preparation; no allocation scales with file duration. Standard-library file buffering and OS caches
are outside the reported buffer count.

Misses produce silence and a missing-frame count, never a wait. A worker read error is cached and
reported on the reader; failed slots are retried only after eviction/repreparation. Live starvation
depends on scheduling. Offline code must preload/service the complete working set outside its
render callback; then conversion matches resident decoding and output is independent of the tested
block plans. A workload exceeding cache capacity must be partitioned before preloading.

Tests cover the six formats and canonical extensible variants, malformed files and limits, EOF,
failed preparation, moves, cache pressure, detected truncation, concurrent discontinuous reads,
bounded prepared memory, offline partitions and the RT guard. Clang checks annotated reader
methods with function-effects. The installed SDK has a separate linked consumer probe. These are
Windows tests, not a ThreadSanitizer proof or a measured disk-latency claim.

## Revisit when

A sampler needs shared multi-voice leases, worker/job cancellation, RF64, compressed streaming,
prefetch prioritisation, file replacement or fade-on-starvation. Those require their own ownership
and product-level tests. See [AUDIO_FILES.md](../AUDIO_FILES.md) for usage and primary specifications.
