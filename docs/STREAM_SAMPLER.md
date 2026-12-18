# Stream sampler

**Experimental API.** `keel::sampler` (Ring 3, M56-B1) adds `sampler::StreamSampler` over the WAVE
page cache. It is correct within the contract below, and it is not yet a sampler a product can ship:
see [What a product still needs](#what-a-product-still-needs). Its declarations may change without a
deprecation period. Include `<keel/sampler/stream_sampler.hpp>` and link `keel::sampler`.

One file supplies up to 128 regions and 64 simultaneous voices; those are allocation limits, and the
tests exercise at most eight voices at once. MIDI keys select regions. Default playback uses the
file's native rate, which must match the configured output rate. M56-B2 adds opt-in fixed region
pitch and file/output rate conversion using the [measured converter](RATE_CONVERSION.md), preserving
the native default and exact unity-source-step path. M56-B3 adds optional source-frame loop
overlaps before conversion.

## Preparing and playing

Prepare on Control with the audio reader and servicing worker stopped. Region coordinates are
absolute file frames with an exclusive end. `end == 0` resolves to the file end; an empty region
list supplies key 60 over the whole file. Empty/invalid/out-of-file regions, duplicate keys and
non-finite gains are rejected. Repreparation failure preserves the old sampler; success replaces
the asset and clears all voices. The caller owns any worker lifetime and must join/stop it first.

```cpp
keel::base::NonRealtime nrt;
keel::sampler::StreamSampler sampler;
keel::sampler::Config config;
config.sampleRate = 48000;
config.voices = 16;
config.maxBlockFrames = 512;
const keel::sampler::Region regions[] = {
    {36, 0, 12000, false, 1.0f},
    {38, 12000, 24000, true, 0.5f},
};
auto status = sampler.prepare(nrt, path, config, regions);
if (!status.ok()) { return; }
// Allocate host/output storage before starting the reader and worker.
```

On the audio owner, call `process(output, sortedEvents)`. It replaces output and accepts canonical
`NoteOn`, `NoteOff` and `NoteChoke` events. Other event kinds, tuning, per-note expression and
known note length are ignored. Decode raw MIDI with the existing event codecs before calling.
Keys select regions, including for notes with host IDs. An unmapped/invalid note-on or a refused
voice increments `droppedNotes`; zero velocity acts as note-off. Velocities must be finite in
[0,1]; region gain must be finite in [0,4]. The mix has no automatic normalisation or limiter and
preserves the decoder's sample values, including non-finite float data.

Events use local frame offsets, in nondecreasing order. Same-frame events keep arrival order.
Events at the block end apply after its audio; zero-frame blocks can deliver frame-zero controls.
Invalid ordering, offsets, event count or output shape produces silence and an error without
changing voice state. Output views must point to valid writable storage with the file's channel
count and no more than the configured maximum frames. Event input memory must not alias output.

Voices use the existing allocator's note identity: two host IDs match by ID; otherwise the set
port/channel/key fields select the note. A matching note retriggers from its region start. New
notes take a free slot, then steal the oldest (releasing voices first); `stealOldest == false`
refuses new notes when full. Note-off releases all matching held voices; a repeated note-off does
not restart an existing release. Choke stops matching held or releasing voices immediately.

Attack and release are linear, measured in output frames, including pitched playback. Attack starts at zero on the
first sample and reaches full gain after `attackFrames`; zero disables it. Release starts from
the next sample's current envelope gain and reaches zero after `releaseFrames`; zero stops at
the note-off. Integer sample ages make these curves independent of callback boundaries. Natural
region end frees a one-shot voice; a looping region wraps during release as well. Default loops
wrap the complete range, including one-frame loops. Optional overlaps blend tail and head, then
resume after the head overlap as described below. Seeks, retriggers and steals remain abrupt.

`voice(slot)` returns a snapshot of the current note/cursor/release state. `seekVoice` accepts a
frame inside that active voice's region and keeps its envelope. Pitched seeks reset filter history
and phase. The observer also reports the next audible source fraction/divisor. Slot indices may change ownership
on note events, so they are not durable or asynchronous handles. All voice observers and controls
belong to the audio owner; copy telemetry through KEEL's existing publication primitives for a UI.
`reset` clears voices, steals and dropped-note counts but retains the immutable cache and requests.

## Disk servicing and memory

Every voice shares one `WavePageCache`; voices render in ascending slot order on one audio owner.
The scratch buffer is reused per voice. `process`, `prefetch`, reset, seek and observers are
annotated `KEEL_RT`: the clang-cl builds check the instantiated live call path with function-effect
analysis, and the Guarded runtime probes check it on every compiler. No callback allocation, file
operation or waiting is introduced. `voices::Allocator` exposes explicit RT annotations for the
calls this path uses, including its `releaseAll` matching helper.

Call `prefetch` to request up to the next `maxBlockFrames` of each active voice, including loop
wrap. It returns false if any request is refused. Note-on/seek and missing-page reads also request
pages. On one worker, call `service(nrt, maxPages)` at a cadence the product chooses. Service calls
for this player must not overlap. There is no internal thread or scheduling promise. Cache
requests can fill during note bursts; a product must choose a cache/prefetch horizon appropriate
to its disk and voices. This version does not promise measured disk deadlines or parallel readers.

Call `prefetch` after `process`, in the same callback. It requests from each voice's current
cursor, so after a block it asks for the next `maxBlockFrames`, and a page it newly asks for is not
read before the host has asked for as many whole blocks as fit in `maxBlockFrames`. That time, less
the callbacks' own, is the worker's whole lead. Called before `process` it asks for the block about
to be rendered, the lead is one host block shorter, and when `maxBlockFrames` equals the host block
there is none. Within the lead the worker must load every page that falls due. `service` loads at
most `maxPages` per call and walks the slots in a fixed order, not in order of need, so when several
voices cross into new pages in the same block, its wakes per lead times `maxPages` must cover one
page per voice, and the resume pages of every loop that wraps. A larger `maxBlockFrames` lengthens
the lead for four bytes of scratch per frame and channel, but each voice then holds more pages, so
the cache must grow too.

Size the cache for the voices. `Config` defaults to 32 pages for its 16 voices, two per voice,
which is what a one-shot voice needs at the defaults. Let H be the source frames one block can
consume (`maxBlockFrames` at the native rate; for a pitched region, the block times its source step
plus the converter's lookahead) and P the page size in frames. A one-shot voice holds up to
ceil((H-1)/P)+1 pages. A looped voice, with or without an overlap, holds up to twice that, because
the tail before the wrap and the branch it resumes on can each cross a page: 4 at the defaults. When
the voices together need more pages than the cache has, a new request replaces the least recently
used ready page even when the next block reads it, and `prefetch` still returns true, because it
is false only when every slot is pending. The loop-wrap test in `stream_sampler_test.cpp` shows both
at its own geometry: a loop that plays clean with four pages misses with three, after a block whose
`prefetch` accepted every request.

A page whose read failed stays failed while anything asks for it: a request from `prefetch`, a
note-on or a seek counts as a use, so a voice that keeps prefetching the page keeps it cached and
never reads it again. It is read again only after the cache evicts it, or when the file is prepared
again; `reset` keeps it.

Missing source samples become zero and advance cursor/envelope time. `missingVoiceFrames` counts
each voice's affected output frames, so two fully missing voices over eight frames report 16.
For pitched voices, FIR support may include both cached and missing samples, so partly starved
output need not be silent. `missingSourceFrames` counts missing source reads including lookahead.
A detected read error
is returned separately. The asset must remain immutable while open; old cache pages are not
refreshed after external edits. Reprepare with both users stopped to replace the file.

| Bound | Default / hard limit |
|---|---|
| Voices | 16 / 64 |
| Regions | Whole file at key 60 / 128 unique keys |
| Maximum block | 512 / 65536 frames |
| Events per call | 512 / 16384 |
| Attack / release | 64 / 256 frames; each at most 1<<24 |
| Sampler scratch | One aligned planar buffer; default cap 8 MiB |
| File cache | 32 pages of 4096 frames by default; `WaveCacheConfig` limits, including its separate page and conversion-scratch caps |

Scratch is checked before allocation. `bufferBytes()` reports cache slot/page/conversion buffers
plus sampler scratch. It excludes fixed sampler/allocator/region state, allocation overhead,
CRT buffering and OS caches. No allocation scales with file duration or note count after prepare.
Rendering costs scale with active voices, frames, region wraps and cache-slot searches; no CPU
speed or total-framework performance claim is made.

## Deterministic offline rendering

`processOffline(nrt, output, events)` uses the same event, envelope and mixing code with a separate
compile-time source path. It services one required page at a time before consuming it. This lets
even a one-slot cache render several voices at distant positions without needing their combined
working set resident. There is a bounded drain/load pass per page, not a retry-until-ready loop.

Both live users must be stopped while offline code takes over their roles. Do not call this API
inside a plug-in callback, even when the host declares an offline bounce: the host callback is a
Realtime role whatever the host's offline flag says, and RS-2 forbids I/O there
([REALTIME_SAFETY.md](REALTIME_SAFETY.md) §2 and §3). A plug-in's offline bounce therefore renders
through the live path, where a page that is not ready becomes silence; what makes such a bounce
gap-free is under [Offline bounce](#what-a-product-still-needs). The supplied external renderer
owns the whole execution loop and can call the NonRealtime API directly.

Require zero missing frames and no error before accepting an offline block. A failed disk read may
leave partial audio and advanced voices; reject the render and prepare the file again before
retrying. `reset` clears the voices but keeps the failed page cached.
Live output during starvation depends on servicing timing; deterministic offline equivalence
applies when all requested data is available. No asynchronous asset cancellation or retirement
protocol is added by this API.

## External example and tests

`examples/stream_sampler` is a complete, independent CMake consumer. Because the API is
experimental, the SDK does not install it: build it from the source tree against an installed SDK
with `find_package(Keel)` and run `keel-stream-sampler input.wav new-output.wav [block-frames]`. Its
README documents the three-second score and memory scope. It refuses existing output, missing
samples and non-finite output. Its output is buffered for the existing WAV writer; the input asset
remains streamed.

The nine sampler tests cover exact native samples, an independent resident score, multiple block
plans and zero-frame calls, event/envelope timing, one-frame loops, source offsets, identity,
stealing/drop policy, seeks, quiescent replacement, moves, malformed calls, storage bounds, cache
starvation, RT guards and 3000 discontinuous reads with a servicing worker, bounded by a hang guard
rather than a throughput deadline. One test runs the class inside `processor::Instance` with no
callback I/O. One plays loops longer than the cache live, plain and with a 16-frame overlap, native
and pitched, with `prefetch` after each block and the worker between blocks, and requires five wraps
with no missing frame, no refused request and output identical to `processOffline`. Removing the
wrap request from `prefetch` fails all four of those passes, resuming at `begin` instead of
`begin + overlap` fails the two overlapped ones, and sizing the wrap request in output frames fails
the two pitched ones; the other tests fail none of the three. Its fifth pass, with three pages, is
the shortfall described under [Disk servicing and memory](#disk-servicing-and-memory).

The SDK leg's `--examples` group builds the example in Guarded and Release against the installed
SDK, renders an audible stereo fixture at 512- and 31-frame blocks, checks byte-identical output,
correct duration and rate, finite samples and the final silence, and verifies existing-output and
invalid-block rejection. Ownership: [ADR-0032](adr/0032-native-rate-stream-sampler.md).

## Fixed-pitch playback (M56-B2)

Set `Config::enableRateConversion = true` before prepare; `sampleRate` is integer output Hz in
[1,1e9]. Region `pitchNumerator` and `pitchDenominator` are each 1..65536. Their ratio multiplies
the recorded playback speed: 2/1 is an octave up, 1/2 an octave down. Keys select regions; no root
note detection or automatic neighboring-key map is performed. Tuning/expression events remain
ignored. Prepare one region per desired pitch, as `examples/pitched_sampler` does.

The source increment is `(fileRate * pitchNumerator) / (outputRate * pitchDenominator)`. Prepare
reduces it to terms at most 1e9 and rejects steps outside 1/8..8. A step of exactly one uses the
direct path without filtering, even when pitch and rate compensate. Equivalent non-unity ratios
share a plan. Native mode still rejects non-unity pitch and mismatched rates.

```cpp
config.sampleRate = 44100;
config.enableRateConversion = true;
const keel::sampler::Region regions[] = {
    {60, 0, 48000, true, 0.5f, 1, 1}, // recorded pitch, with file-rate conversion as needed
    {72, 0, 48000, true, 0.5f, 2, 1}, // octave up
};
auto status = sampler.prepare(nrt, path, config, regions);
```

The first filtered sample is aligned to the note event, using zero left padding and cached future
source data. No extra scheduling delay is inserted. The sampler never waits, and there is no API yet
to preload a region's attack: a note whose first pages are not cached starts with silence.
`prefetch()` translates the next maximum output block into source reads, including FIR
lookahead/loop wrap, while skipping source already held by the converter. Full queues can refuse
requests; servicing and retries belong to their declared owners.

One-shot duration after note/seek is `ceil(remainingSource / sourceIncrement)`, with zero padding
at region end and no additional FIR tail. Loop filter history and rational phase continue across
wraps. Starts, retriggers and seeks reset history/phase; seeks preserve envelope age and identity.
Abrupt starts/seeks and untreated loop seams may ring/click; optional loop overlaps are described below.
`sourceFrame + sourceFraction/sourceDivisor` is the next audible position, not the read-ahead head.

Missing samples enter converter history once. Later page loads do not repair it; affected output
continues until FIR support no longer intersects the missing interval. Counting is conservative:
zero-weight endpoints or zero envelope gain can count. Reset/retrigger/seek discards the interval.
Detected read errors remain separate; accepted offline blocks must have no errors or misses.

Additional budgets: `maxRateTableBytes` (default 64 MiB) covers unique coefficient tables;
`maxRateStateBytes` (default 64 MiB) covers allocated converter and missing-source history objects.
Each voice/channel has one converter; each voice has a 2048-entry 64-bit missing-prefix ring.
These allocations exist only when some region needs conversion. `maxScratchBytes` covers shared
output scratch plus a shared 256-frame input buffer, and the optional overlap buffer below. `bufferBytes()` includes these, complete
converter/prefix objects and table payloads; it excludes fixed Impl/allocator/region/plan metadata,
allocator overhead and OS/CRT buffering. Reprepare temporarily holds old and new allocations;
budgets limit the new player, not that combined peak. A map of one region per key over ±24
semitones needs 49 plans and more than the default table budget; ±12 semitones fits.

Feeds end at cache-page/region boundaries, at most 256 frames each. Work scales with voices,
channels, frames and taps; tiny loops require more feeds. The clang-cl builds check the compiled
live path, and Guarded probes check it in processing. Each uninterrupted pitched stream inherits
the converter's 2^48 source-frame cap; reaching it reports Capacity and stops that voice. There is no
disk deadline or all-ratio quality promise beyond the converter's recorded measurements. Alias and
image rejection belong to the converter and are gated, where they are gated at all, by `keel_dsp`'s
rate tests ([RATE_CONVERSION.md](RATE_CONVERSION.md) says which); the sampler tests compare output
bit for bit with a resident converter on the same plan, so they prove the integration, not the filter.

Six pitched tests cover resident-SRC references, mixed rates, 1/8..8 steps, tiny one-shots,
one-frame loops, block replays, output-time envelopes, fractions, sharing/budgets, misses/recovery,
seek/retrigger/steal/move and processor callback use. Leaving seek history at its old position made
32 checks fail during development; the restored implementation passes. The SDK leg's `--examples`
group checks the example C/E/G renderer's pitch ratios, channels, duration, final silence, replay
and output preservation. Existing native sampler tests and example remain supported.

Appended Region/Config/RenderResult/VoiceState fields change layouts: rebuild external consumers.
Existing positional aggregates retain defaults. No plugin identity, parameter or persisted-state
schema changes. Ownership: [ADR-0034](adr/0034-fixed-pitch-stream-sampler.md).

[Warm-cache CPU records](../benchmarks/research/pitch-2026-09-12/README.md) include raw Release
JSON and source hashes. Eight pitched mono voices measured 1.055 ms (MSVC) / 1.169 ms (clang-cl)
median per 512 output frames on the i9-14900HX. This is a scalar cost measurement for the specified
short loop and ratio, excluding disk servicing; it is not a deadline or general polyphony claim.

## Loop crossfades (M56-B3)

Set `Region::loopCrossfadeFrames` to X source frames before prepare; default zero preserves
existing output and adds no storage. Nonzero X requires `loop == true` and a region length L
of at least 2X. Invalid lengths or insufficient scratch budget leave the existing player intact.

```cpp
keel::sampler::Region region;
region.key = 60;
region.begin = 12000;
region.end = 24000;
region.loop = true;
region.loopCrossfadeFrames = 256;
// Pass this region to prepare; rate conversion is optional.
```

The last X source frames overlap the first X. For offset i in that overlap, the blend is
`(1-alpha)*tail + alpha*head`, where `alpha = float(i+1)/float(X)`. The first pass starts at
`begin`; reaching `end` resumes at `begin+X`. Thus the repeating period is **L-X source frames**,
divided by the source increment for output time. Do not assume the original region length is
still its musical loop period. Half-length overlaps and length-one overlaps are supported.

The same weights apply to every channel. They sum to one, keeping finite blended input within
the two endpoint values apart from rounding; uncorrelated/opposing signals can lose level.
This blends discontinuous material but does not guarantee smooth derivatives, preserved timbre
or click-free arbitrary loops. Starts, seeks, retriggers, steals and chokes remain abrupt.

Blending happens before SRC, with continuous FIR history and rational phase. Event/envelope
timing stays in output frames. `sourceFrame` reports the main branch's next audible coordinate,
with its existing fraction; the observer jumps to `begin+X` at a wrap. Seeking into the overlap
starts its blend at that exact offset, with reset FIR history and preserved envelope/identity.

If any region enables a crossfade, prepare allocates one shared 256-frame planar float buffer,
regardless of overlap length or voice count. Its storage is the aligned channel-pointer table
plus `256 * channels * sizeof(float)`, included in `maxScratchBytes` and `bufferBytes()`. Native
or converted voices reuse it serially. No extra voice or converter is required for the head.

Crossfaded reads stop at the overlap boundary and both physical page boundaries, at most 256
frames each. The tail is copied before reading the head; offline rendering still works with a
single cache slot. `prefetch` requests both branches. Misses never wait, and available branches
remain audible. `missingSourceFrames` counts both physical reads; `missingVoiceFrames` counts
their union once, or output whose FIR support intersects that union. Zero-weight endpoints
and silent envelopes still count conservatively. Loading pages later cannot repair FIR history.

Four tests cover stereo resident references, native/mixed rates, 1/8..8 source increments,
tiny loops, half-length overlaps, overlaps larger than scratch, exact block replays, seeks,
partial misses, secondary-page prefetch, FIR history and transactional memory limits. Existing
event/release and processor callback cases exercise overlaps too. On a specified mismatched
sine seam, every step through the overlap and wrap is below 0.04, versus a hard jump above 0.39.
This fixture demonstrates seam reduction, not a universal audio-quality threshold.

The pitched example renderer accepts `input.wav new-output.wav [block] [crossfade-source-frames]`.
The SDK leg's `--examples` group uses a short stereo ramp to verify the shortened period and exact
31/512-frame replay, alongside the pitch, duration, silence and output-preservation checks. Its
default is zero. The appended Region field changes its layout; rebuild external consumers. No plugin
identity, parameter or persisted-state changes. Ownership/design:
[ADR-0035](adr/0035-stream-sampler-loop-crossfades.md). CPU and regression provenance:
[research records](../benchmarks/research/crossfade-2026-09-12/README.md).

## A slot that is taken: the steal fade, and ramps in seconds (2026-11-13)

Added by the framework session; the sections above are as they were and describe the default.

With `Config::stealFadeFrames` above zero, a note that takes a sounding slot - a steal, or the same note
again - no longer cuts the voice there. The voice fades linearly from the gain it has over that many output
frames, and the new note starts in the slot on the frame after the fade's last, from its region's first frame
with its own attack. It is late by the fade, and where it starts does not depend on how the host cut the
block: a voice that ends inside a block hands its slot on at that frame, in the unity path and the pitched
one alike. The default, 0, is the cut described above, bit for bit.

- A voice already releasing and nearer its end than the fade keeps the release it has; the new note starts
  when that ends.
- A note released before its turn never sounds: the fade runs out and the slot is free.
- A newer note takes the place of one that was waiting.
- A choke still stops at once, the fading voice included. Seeks stay abrupt.
- While a slot fades, `voice()` reports the note that took it and the source position of the voice still
  fading. `steals()` counts as before.
- `prefetch()` asks for the waiting note's first `maxBlockFrames` as well as the fading voice's remainder.
  A note that starts in the block it was triggered in meets the cache as any note-on does.

`attackSeconds`, `releaseSeconds` and `stealFadeSeconds`, each when above zero, replace the frame count
beside them with `round(seconds * sampleRate)`, never fewer than one frame. A count of frames is another
time at every sample rate: the default attack of 64 frames is 1.45 ms at 44.1 kHz and 0.33 ms at 192 kHz.
A time that is negative, not a number, or longer than 1<<24 frames is refused by `prepare`.

Measured by the test that guards it, for a voice at 0.23 taken by a note with a two-frame attack: the largest
step from one frame to the next where the slot changes hands is 0.2300 cut and 0.0288 faded over eight frames.

Tests: `sampler_a_voice_whose_slot_is_taken_fades_and_the_new_note_starts_when_it_has` (exact values, every
block plan, the cases above, the seconds), `sampler_live_a_note_waiting_for_a_slot_has_its_first_block_prefetched`,
`sampler_pitched_a_taken_slot_fades_and_the_new_note_starts_at_the_same_frame_under_every_block_plan`.

## What a product still needs

The review of this work (2026-09-14) found the sampler correct within its contract. Before a sampler
built on it can ship:

- **Attacks.** Keep each region's head resident, so a note whose audio is not yet cached keeps its
  attack instead of starting with silence. Size the head in source frames: at least what the first
  `maxBlockFrames` of output consume, which for a pitched region is the block times its source step
  plus the converter's lookahead, plus whatever margin the product's worker needs. Keep every page
  that range overlaps, not only the page holding `begin`. A test of it must first stream at least
  as many distinct pages as the cache holds; before that, a head that was only loaded, and can still
  be evicted, passes too.
- **Offline bounce.** A host's bounce runs the realtime process callback, which is a Realtime role
  whatever the host's offline flag says ([REALTIME_SAFETY.md](REALTIME_SAFETY.md) §2 and RS-2), so
  nothing there may service the cache, and the product's worker runs with no ordering against the
  callback. A bounce is gap-free only if everything it reads is resident before the callback runs
  and is never evicted. `configure()` receives `RenderMode::Offline` and the NonRealtime token, so a
  product can load its working set there when it fits the cache (at most 64 pages); `StreamSampler`
  has no call for that yet, and it belongs with the attack heads above. Otherwise only
  `processOffline`, in a driver that owns its loop, is gap-free for any asset size. A live bounce's
  misses can be reduced and are reported in `missingVoiceFrames`, but not ruled out; with a worker
  that loads every request between callbacks and a cache that holds the voices' working set, the
  misses left are cold attacks. A longer prefetch horizon gives a late worker more lead and does
  nothing for an attack; today the horizon is `maxBlockFrames`, fixed at prepare, so it can follow
  the render mode in `configure()` but not `FlagOffline` per block. **NOT VERIFIED:** loading at
  configure time helps only with hosts that configure or activate the plug-in again before a
  bounce. The VST3 adapter also raises `FlagOffline` per block from the host's process mode without
  a new setup, and the CLAP adapter applies a render mode at the next activation; no host was run.
  Allowing a bounded wait in an offline-flagged callback would change RS-2 and is the owner's
  decision.
- **Many files.** Share one cache, one worker and one voice pool across the files of an instrument.
- **Cache policy.** Protect the pages active voices need from eviction; retry a page whose read failed.
- **Pitched voices.** Offer short-kernel interpolation: the long FIR measured about 130 µs per mono
  voice per 512-frame block, which does not scale to large polyphony.
- **Voice transitions.** Fade stolen, choked and retriggered voices.
- **Content.** Velocity layers and round robin, pitch bend and MPE, loop points read from the WAVE
  `smpl` chunk, and AIFF and FLAC streaming.
- ~~**Paths.**~~ Done 2026-09-24: `base::File` opens UTF-8 paths through the wide API on Windows
  (keel/base/path.hpp), so a file whose name is outside ASCII, or outside the host's code page, streams.
