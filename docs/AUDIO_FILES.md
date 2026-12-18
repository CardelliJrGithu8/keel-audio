# Audio files

`keel/audiofile` (Ring 1, M39) reads audio files: what a sampler, a convolution reverb or a granular
engine loads from disk, and what the file dialogs and dropped paths of M38 hand a product. It reads
three containers itself and four compressed ones through the operating system's codecs (section 10),
and writes one, WAVE (section 8): what a product exports. The offline tooling's `render::writeWav`
writes through it, so the framework has one WAV writer.

## 1. What it reads

| Container | Codings | Notes |
|---|---|---|
| WAVE (`RIFF`/`WAVE`) | PCM 8, 16, 24 and 32 bit; IEEE float 32 and 64 bit | `WAVE_FORMAT_EXTENSIBLE` carries the real coding in its sub-format; RF64 states its true sizes in `ds64`. 8-bit PCM is unsigned by definition, every other depth is two's complement |
| AIFF and AIFF-C (`FORM`/`AIFF`, `FORM`/`AIFC`) | uncompressed PCM of any depth up to 32 bits; `fl32` and `fl64` | Big-endian by default; AIFF-C's `sowt` is the same PCM the other way round, and `twos` spells the default out. Any other compression type is refused rather than guessed at |
| FLAC (`fLaC`) | whatever the stream codes | Decoded by the vendored `dr_flac` (docs/DEPENDENCIES.md); native streams only, not FLAC inside an Ogg container |
| MP3, AAC (ADTS and MPEG-4), WMA (ASF) | whatever the operating system decodes | Decoded by Media Foundation on Windows, from a file only; `Unsupported` on macOS and Linux for now (section 10) |

Everything arrives as the same thing: de-interleaved 32-bit float in an `audio::Buffer<float>`, with
the rate the file was recorded at. Integer samples scale so that full-scale negative is −1.0, which
is the convention `keel/audio`'s own conversion kernels use.

## 2. The shape of the interface

```
Container sniff(bytes)                        which container these bytes begin like
Result<Info> inspect(bytes)                   the header alone: rate, channels, frames, depth
Result<Clip> decode(nrt, bytes, limits)       the whole file
Result<Info> inspectFile(nrt, path)
Result<Clip> decodeFile(nrt, path, limits)
```

`Info` is what the file says about itself before a sample is read, so a product can show a length or
refuse a rate without paying for a decode. `Clip` is the samples plus the rate, and it keeps the
`Info` it came from, so a product can say what it loaded.

Resident decoding and file access are non-realtime: they allocate, read files and take as long as
the file is long. The separate page-cache reader in section 7 can run on the audio thread.

**Decoding does not implicitly resample.** A file at 44.1 kHz loaded into a 48 kHz engine keeps its own rate in the
clip, and the product decides what to do about it, because only the product knows what that
conversion is worth. The grain engine already folds a source's rate into its read increment
(docs/GRAINS.md); a convolution impulse response records the rate it was measured at and nothing
converts it. Products can now explicitly use `dsp::RateConversionPlan` and `RateConverter<float/double>`
for fixed-ratio conversion; see [RATE_CONVERSION.md](RATE_CONVERSION.md). The installed WAVE converter
demonstrates this, while automatic decode/IR/sampler rate conversion remains separate work.

## 3. Untrusted bytes

A file is untrusted input, whether it came from a dialog, a drop, or a directory a product scanned
(docs/ARCHITECTURE.md). Three things follow, and they are the reason this module exists rather than
a `readWav` somewhere convenient.

- **Every read is bounds-checked.** The container parsers read through one cursor
  (`src/cursor.hpp`) whose every operation reports whether it happened and which never reads past
  the span it was given. A chunk that claims more than the file holds is read for what is actually
  there; the walk stops rather than wrapping.
- **Nothing is allocated on the strength of a number a file made up.** The header is read first, and
  what it asks for is checked against `Limits` before the buffer exists. `kFrameCeiling` is the
  frame count no caller can raise past, because the buffer behind a clip counts frames in 32 bits
  and a count near that edge rounds up to nothing inside it. WAVE and AIFF take their length from the
  bytes present. FLAC states its length in a header, so its buffer is the smaller of that claim and
  what the stream's bytes could carry at the format's densest (65535 frames for every nine bytes):
  until 2026-11-11 the claim alone sized it, and a stream of a few dozen bytes stating 2^28 frames
  cost a gigabyte before a frame was decoded.
- **A malformed file is refused, not repaired.** `Corrupt` for a container that does not hold
  together, `Unsupported` for a coding Keel does not read, `Capacity` for a file that wants more
  than it is allowed. A truncated file is the one exception: what is actually there is read, because
  a recording cut short is worth reading.
- **A clip holds the frames the file carried, and says so.** That is what "read" means above, and it is
  one rule for every container: a partial recording is never padded out to a length it does not have,
  because silence at the end of a clip that reports itself as whole is a lie a sampler will loop over and
  a duration will repeat. WAVE takes the data chunk's own length and AIFF the smaller of the chunk and the
  header's count, so neither can inflate; FLAC and the coded containers state a length in a header and
  learn the truth only by decoding, so their clip is cut to what arrived, and its `source` describes the
  clip. `inspect` is the one place that reports what a header claims, which is what a caller comparing the
  two wants. A stream that yields no audio at all is `Corrupt`, not a clip of silence. FLAC padded to
  STREAMINFO's claim until 2026-09-27; MPEG-4 and ASF go further and refuse a file that falls more than
  8,192 frames short of a stated length, because a black-box decoder's own drift is a frame or two (§10).

WAVE and AIFF are Keel's own parsers because they are simple and their error handling is the point.
FLAC is not: it is a real codec, and the vendored decoder is behind the same limits, linked PRIVATE
so its header never reaches a Keel interface. `tests/fuzz/fuzz_audiofile.cpp` covers all three from
one entry point, seeded with one real file per container.

## 4. Where the samples go

A clip's buffer is not the layout an engine wants, and that is deliberate: `grains::Sample` pads
every channel with guard frames for its interpolators, and `conv::ImpulseResponse` holds partitioned
spectra rather than taps. A product copies a clip's channels into whichever of those it is filling.
The reader's job ends at "here are the samples and the rate they were recorded at".

A product reaches the reader by naming it: `keel_add_module(<product> DEPENDS ... audiofile)`.

## 5. Costs and limits of this version

The whole file is read into memory and then decoded, so peak memory is the file plus the decoded
audio. The defaults refuse a file over 2 GiB and a decode over 1 GiB of float, which suits a plugin
loading a sample somebody chose.

The bounded RIFF/WAVE range reader and page cache in section 7 are implemented. The native-rate
region sampler now uses them ([STREAM_SAMPLER.md](STREAM_SAMPLER.md)). Deferred: cancellable asset
jobs and parallel voice readers; RF64/AIFF/FLAC streaming; writing AIFF and FLAC;
Ogg; compressed containers on macOS and Linux. Fixed-ratio SRC is available separately in `dsp`; it
is not implicit in these reader/cache APIs.

## 6. Tests

`keel/audiofile/tests/audiofile_test.cpp` builds every file it reads, byte by byte, so the suite
carries no binary fixtures and each format's shape is written down where it is checked: WAVE at
every depth including extensible and RF64, AIFF and AIFF-C in both byte orders and at three depths,
and a FLAC stream of one verbatim frame with both of its checksums. It also decodes the three files
in the fuzzer's seed corpus, so a seed that stopped parsing cannot sit there unnoticed.
`writer_test.cpp` covers the writer (section 8).

## 7. Bounded WAVE streaming (M56-A1)

Include `<keel/audiofile/wave_stream.hpp>` and link `keel::audiofile`. `WaveReader::open` reads
bounded chunk headers and allocates interleaved conversion scratch; `read(nrt, firstFrame, view)`
seeks and decodes at most the configured frame count. Neither operation reads the entire file.
PCM 8/16/24/32 and float 32/64 are supported, including canonical extensible GUIDs with valid bits
equal to container bits. Decoding shares the resident converter, including its float/non-finite
semantics. The output has the original channel order and sample rate; offsets are absolute frames.

The streaming parser requires a complete RIFF boundary, chunk padding, complete audio frames,
one fmt chunk and one data chunk, consistent byte rate/block alignment, and a supported format.
Unknown chunks are skipped with seeking. RF64 and reduced-valid-bit extensible data return
`Unsupported`; malformed headers return `Corrupt`; configured size/count caps return `Capacity`.
The older resident decoder retains its truncated-recording recovery and broader format support.

`WaveReadLimits` defaults to 64 channels, 4096 frames/read, 4096 chunks, 4 GiB + 8 file bytes and
8 MiB scratch. Frames/read has a hard ceiling of 1<<20, channels 64, chunks 1<<20. Scratch is
`channels * bytesPerSample * maxReadFrames`, checked before allocation. A `WaveCacheConfig` adds
1..64 slots (default 8) and a default 32 MiB cap for slot storage plus aligned planar audio. Its
reader's maxReadFrames is the page size. `bufferBytes()` reports slots + pages + conversion scratch;
it excludes the small implementation object, allocator overhead, CRT buffering and OS caches.
Memory does not scale with file length. Failed open/prepare preserves a previously usable object.

`WavePageCache` has exactly two users:

- One audio reader calls `request(frame)` to prefetch and `read(firstFrame, view)` to copy samples.
  Both are annotated `KEEL_RT`. Reads also request missing pages. Work is bounded by output length
  and configured slots; there is no allocation, disk I/O, lock, wait or retained page pointer.
- One worker calls `service(nrt, maxPages)`. It visits at most one pass of the slots and decodes at
  most maxPages; 0 does nothing. No internal thread is launched. A product can use a shared worker
  pool provided calls for this cache never overlap and worker handoff is synchronised.

Request returns false at EOF, before preparation or when every slot is pending/loading. Requests
for an existing page count as recent use; other requests replace the least recently used ready
page. Misses emit silence and increment the returned `missingFrames`; EOF silence does not count
as starvation. `copiedFrames` counts actual file frames. A detected disk failure zeroes the page
and is reported in `error`; failed pages stay cached until evicted or reprepared. The cache does
not retry them every block, and a request for a failed page counts as a use, not a retry, so a
reader that keeps requesting it keeps it cached and failed. Destination views must point to valid writable storage with exactly
the file's channel count. Reader errors zero the destination; a range beyond EOF returns no frames.

For deterministic offline rendering, request every page intersecting a block, service those
requests outside the audio callback, and require `missingFrames == 0` and no error before accepting
the rendered block. The whole block's page set must fit, and previous pending work must be drained.
For example, with the defaults a 512-frame block crosses at most two 4096-frame pages:

```cpp
keel::base::NonRealtime nrt;
keel::audiofile::WavePageCache cache;
auto prepared = cache.prepare(nrt, path); // check prepared before proceeding
if (!prepared.ok()) { return; }
keel::audio::Buffer<float> block(nrt, cache.info().channels, 512);
const uint64_t first = 4000;
for (uint64_t page : {uint64_t{0}, uint64_t{4096}}) {
    if (page < cache.info().frames && !cache.request(page)) { return; }
}
(void)cache.service(nrt, 8); // offline only; live products run this on their worker
auto result = cache.read(first, block.view());
if (result.error.isSet() || result.missingFrames != 0) { return; }
// Consume block, including any zero-filled EOF tail.
```

Live starvation is scheduling-dependent and therefore cannot promise identical output for different
block plans. The page cache itself has no sampler cursor or resampling, no cross-voice page leases, cancellation or
seek-generation API. Absolute page keys prevent an old seek response from masquerading as a new
one. Prepare, move and destroy only after both users stop; keep the opened file immutable. Detected
short reads surface errors, but cached data is not refreshed after external file edits.

`wave_stream_test.cpp` adds exact resident/analytic comparisons for twelve format variants,
malformed/limit cases, offset views, short reads, moves, EOF, stale-page prevention, prefetch
retention, cache pressure and four offline block plans over a file whose audio payload is >10 times
the total reported cache buffers (slots, aligned audio and conversion scratch). Stale-page
prevention is checked for both pending states: a request refused while every slot is Requested, and
a two-thread tripwire for a slot re-targeted while the worker is loading it.
A two-thread test performs 10,000 discontinuous hits, checking silence on misses and exact data on
hits. It waits for each hit before the next request, so it never reaches a Loading slot. The
tripwire does: it asks for two new pages per pass, from eight pages over three slots, without
waiting for the last pair, until 500 hits, and checks every copied frame. It can catch that defect
only while both threads have a core; pinned to one core it misses it, and correct code cannot fail
it. The Guarded probe checks audio-side allocations/file operations; Clang function-effects and
ASan complement it. This is not measured disk deadline performance or a race-sanitizer result.
`scripts/fixtures/wave_stream_sdk_probe.cpp` exercises the installed SDK in both generated products.

Original implementation from primary specifications reviewed 2026-09-11:
[IBM/Microsoft RIFF specification](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/WAVE/Docs/riffmci.pdf),
[Microsoft WAVEFORMATEXTENSIBLE](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ksmedia/ns-ksmedia-waveformatextensible)
and [Microsoft 64-bit CRT seeking](https://learn.microsoft.com/en-us/cpp/c-runtime-library/reference/fseek-fseeki64?view=msvc-170).
Ownership decision: [ADR-0031](adr/0031-bounded-wave-streaming.md).

## 8. Writing WAVE

Include `<keel/audiofile/writer.hpp>`. It writes RIFF/WAVE, what a product exports: a render the user
saves, a batch of them, the file a drag into a DAW carries. Spectral Scrambler asked for it
(products/spectralscrambler/docs/KEEL_AUDIT.md §2.3), and Bad Memory links `keel::render` into its
editor for the tooling's writer. `render::writeWav` is now a thin wrapper over this one.

```
Result<uint64_t> waveFileBytes(channels, frames, coding)               the file's length, or its refusal
Result<vector<byte>> encodeWave(nrt, channels or view, rate, options)  the whole file in memory
Status writeWaveFile(nrt, path, channels or view, rate, options)       the same bytes, to a UTF-8 path
```

The samples go in the way the reader hands them out: de-interleaved float, as one span per channel or
an `audio::View`, so a decoded clip is written back with `clip.samples.constView()` and
`clip.sampleRate`. The rate is stored as the nearest whole number of hertz, the only kind WAVE has.

**Codings.** `WaveCoding::Pcm16`, `Pcm24` (the default) and `Float32`.

**The quantisation rule.** An integer coding of N bits writes the code nearest x·2^(N−1), a tie going
to the even code, held to [−2^(N−1), 2^(N−1) − 1]. The scale is the reader's inverse: the reader
reads a code k as k/2^(N−1) (section 1), so −1.0 is the lowest code, +1.0 is held one step short of 1
at the highest, and a clip decoded from an N-bit file is written back as the codes it was read from.
The 16- and 24-bit tests decode what they wrote, compare every sample with the rule worked out again
in the test, then write the decoded clip back and compare the bytes. Scaling by 2^(N−1) − 1 instead
would move every code above half scale down a step on each save; injected, it moved 8803 of the
test's 18068 samples at either depth. `keel/audio`'s device-edge kernels
`convertFloatToInt16`/`Int24`/`Int32` scaled that way until 2026-09-27, and a file and a device
carried different codes for the same sample; the rule is now `audio::integerCode` in
`keel/audio/ops.hpp`, which this writer and those kernels both call, and a test puts the same samples
through both and compares every code (docs/DEVICES.md §2). Ties go to the even code because at 24
bits they are common, not a corner: every float from
0.5 up is either a code or exactly halfway between two. Of the test's 1164 uniform samples between
0.5 and 1, 569 are ties; their mean rounding error as written is +0.0056 steps, and ties sent away
from zero would have made it +0.2444, an error that follows the sign of the signal. The rounding is
exact and does not read the thread's floating-point rounding mode.

**Out of range and not a number.** The integer codings hold anything past the rails at the rails.
Float32 writes every finite sample bit for bit: past full scale, −0 and subnormals included. A NaN
or an infinity is written as 0 in every coding, dithered or not.

**Dither.** `Dither::Triangular` adds TPDF noise of up to one step either way (the difference of two
uniform draws, two steps peak to peak) before an integer coding rounds. It is off by default, and
Float32 ignores it. The noise is a pure function of `ditherSeed`, the channel and the frame: the chain
of `dsp::Rng::derive`, written out in the writer because audiofile does not depend on dsp. So the same
samples, options and seed give the same bytes from either entry point, however the file is cut into
blocks. Measured on three channels of 2^17 frames, a half-scale sine on two and a ramp on the third:
every dithered code within one step of the undithered one, the error against the exact input under
1.5 steps everywhere, its mean 0.00021 steps and its RMS 0.50047 steps at 16 bits (0.00016 and
0.50052 at 24), where TPDF predicts 0 and 0.5. Seeds 7 and 8 differ in 176873 of 393216 samples, and
the two channels that carry the same sine in 59049 of 131072 frames.

**The header** follows the coding and the channel count, as the specifications ask:

| Coding and channels | Format tag | fmt chunk | fact chunk |
|---|---|---|---|
| 16-bit PCM, one or two channels | `WAVE_FORMAT_PCM` | 16 bytes | none |
| 32-bit float, one or two channels | `WAVE_FORMAT_IEEE_FLOAT` | 18 bytes, an empty extension | the frames |
| 24-bit PCM in any number of channels, and any coding in more than two | `WAVE_FORMAT_EXTENSIBLE` | 40 bytes, valid bits equal to the container | the frames |

An extensible file's channel mask is front centre for one channel, front left and right for two, and
0 for more: no speaker positions (`KSAUDIO_SPEAKER_DIRECTOUT`), which is the honest answer for stems.
A product cannot state a speaker layout yet. A data chunk of odd length (24-bit, an odd number of
samples) is followed by the pad byte, and the RIFF size counts it. The tests check every layout byte
for byte against the specifications' tables written out in the test, and open every file they write
with the strict streaming reader of section 7, which checks the RIFF size against the file, the pad
byte, the byte rate and block alignment, and the whole sub-format GUID. The resident reader does not
notice a missing pad byte; the streaming reader refused the files when one was left out on purpose.

Sources, read 2026-09-25: Kabal's [WAVE file specifications](https://www.mmsp.ece.mcgill.ca/Documents/AudioFormats/WAVE/WAVE.html)
(the three layouts; a fact chunk for every format but `WAVE_FORMAT_PCM`, counting samples per channel;
when `WAVE_FORMAT_EXTENSIBLE` should be used) and Microsoft's
[WAVEFORMATEXTENSIBLE](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/ksmedia/ns-ksmedia-waveformatextensible)
(valid bits, the channel mask and `KSAUDIO_SPEAKER_DIRECTOUT`).

**Refusals, never truncation.** `InvalidArgument` for no channels, channels of different lengths, a
view with frames and a null channel, a rate that does not round to between 1 and 2^32 − 1 hertz, and a
coding or dither that does not exist. `Capacity` for what plain RIFF cannot hold: a file whose RIFF
size (the file less its first eight bytes, the pad byte counted) would pass 32 bits, so that the
largest file is 2^32 + 7 bytes (2147483629 frames of 16-bit mono, or 1431655740 of 24-bit mono, where
one frame more would fit but for its pad byte); a frame wider than the format chunk's 65535 bytes; and
a byte rate past 32 bits. Keel writes no RF64. `writeWaveFile` checks all of this before it opens the
file, so a refused write leaves the path as it was. If the file system fails a write part-way, the
writer removes the file, so no header promises samples that never came. That path ran with a failure
injected into the second block; it has not met a real full disk (NOT VERIFIED).

**Threads.** Control and workers. The entry points that allocate or touch a file take the non-realtime
token, and the file goes through `base::File`. Called in a realtime scope, the writer is reported by
the guard for both: in Guarded, writing a small file and encoding it once in memory gave 5 file-I/O
and 5 allocation reports.

**Cost.** `encodeWave` holds the whole file in memory; `writeWaveFile` encodes 64 KiB at a time. No
benchmark exists: NOT MEASURED.

## 9. Validation

The eight streaming cases brought the audiofile harness to 15, the writer's ten (section 8) to 25, and
the operating system's codecs' sixteen (section 10) to 41.
The review of 2026-09-14 re-ran the four
Windows build/test legs, AddressSanitizer, the ODR audit and the SDK leg, whose `--examples` group runs
the streaming probe through installed headers in both products and configurations; STATE.md records
the counts. `WavePageCache` is experimental API: a page whose read failed stays failed while its
reader keeps requesting it, and is read again only after eviction or when the file is prepared
again; the cache can evict a page an active reader needs next. No sampler, DAW or native Mac
acceptance is claimed.

To reproduce, build `keel_audiofile_tests` in each configuration, run its `--filter stream` cases,
then run the complete CTest suite and `scripts/odr_audit.py` for that build/configuration. Use
`scripts/win-env.cmd python scripts/sdk_smoke.py --examples --staging <new-directory>` for installed consumers.
The CTest runs also cover layering, documentation, dependency manifests and installed-header audits.

## 10. Compressed audio through the operating system

MP3, AAC and WMA are decoded by the operating system's own codecs, so Keel carries no code of its own
for them and their licences come with the system (docs/DEPENDENCIES.md). On Windows that is Media
Foundation. On macOS and Linux there is no system reader yet and these containers are `Unsupported`;
macOS's would be ExtAudioFile, with M11. Spectral Scrambler asked for it
(products/spectralscrambler/docs/KEEL_AUDIT.md §2.2): its JUCE version read MP3 and WMA through Windows.

| Container | Recognised by | Files |
|---|---|---|
| `Mp3` | an ID3v2 tag, or an MPEG-1, 2 or 2.5 layer III frame header that the header where its frame ends agrees with | .mp3 |
| `Adts` | an ADTS header confirmed the same way, alone or right after an ID3v2 tag | .aac |
| `Mpeg4` | an `ftyp` box at the start | .m4a, .mp4, and the audio of a video |
| `Asf` | the ASF header object's GUID (16 bytes) | .wma, and the audio of a .wmv |

`needsSystemCodecs(container)` says which containers these are, and `checkSystemCodecs(nrt)` whether
this machine reads them at all, with the reason when it does not, so a product can ask before it lists
.mp3 in a dialog. They are read **from a file only**: `decodeFile` and `inspectFile` hand the path to
the system, and `decode(bytes)` and `inspect(bytes)` answer `Unsupported`. Media Foundation reads the
file itself, and keeping the in-memory entry points out of it keeps `tests/fuzz/fuzz_audiofile.cpp`,
which feeds them arbitrary bytes, out of codecs that are not Keel's to fuzz. A test counts every entry
into the system decoder and requires none from memory. A 61-second run of the fuzzer, seeded with the
first 4 KiB of one file of each of these kinds, made 7,496,627 inputs without a crash, and its process
held no Media Foundation library when its modules were listed 20 and 45 seconds in.

**What comes back** is the same `Clip` as for every other container: de-interleaved float at the
decoder's own rate, never resampled. Media Foundation is asked for 32-bit float, or for integer PCM
from a decoder that offers no float, which Keel's shared conversion turns into float. `Info::sampleType`
is `SampleType::Coded` and `bitsPerSample` is zero: the file holds a codec's bitstream, not samples of
a depth. The rate and channels are what the decoder delivers, read after its first frame, because a
decoder may settle its format there (HE-AAC doubles its rate once it finds the SBR data; NOT VERIFIED,
no HE-AAC encoder on this machine). Only the first audio stream is decoded, and a stream whose format
changes after audio has been kept is refused as `Unsupported`.

**Lengths.** `inspectFile`'s `frames` is the length the file states: MPEG-4 and ASF carry one in their
headers, and for MP3 and ADTS Media Foundation estimates one from the file's size. A decoded clip's
`Info` counts what was decoded. Measured with this machine's own encoders on a 2-second tone (88,200
frames at 44.1 kHz), the difference being each codec's priming and padding:

| | Decoded | Stated |
|---|---|---|
| AAC in MPEG-4, 128 kbit/s | 89,088 (+888) | 89,087 |
| AAC in ADTS, 128 kbit/s | 89,088 (+888) | 88,971, estimated |
| WMA, 96 kbit/s | 90,112 (+1,912) | 90,052 |
| MP3, 128 kbit/s | 90,480 (+2,280) | 90,799, estimated |

**Limits** are checked twice: against the channels and the stated length before anything is
allocated, and against the audio as it arrives, because a stated length can be wrong (every codec
above but MP3 states a little less than it decodes). Either refusal is `Capacity`. The file's size is
checked against `maxFileBytes` before the system sees the file. While its length is unknown the decode
gathers the audio in blocks of 65,536 frames, then copies them into a buffer of exactly that length,
so **peak memory is twice the decoded audio**.

**Cut files.** MPEG-4 and ASF state their length, so a decode that ends more than 8,192 frames short
of it is refused as `Corrupt` ("it was cut off"). The margin is wider than these codecs' priming and
padding; a file cut by less reads as the shorter file it now is. Media Foundation's own MPEG-4 writer
puts its index after the audio, so a file it wrote cannot be opened at all once cut. MP3 and ADTS are
streams of frames with no length of their own: one cut anywhere is a shorter stream and reads as that,
and its `Info` says the frames it holds, never the length it had. A file of any of the four kinds cut
inside its first 48 bytes is refused.

**Names.** Media Foundation picks a reader by the file's extension first. Keel gives it a name that
says what sniff found (ending .mp3, .aac, .m4a or .wma) and lets it try its other readers when that one
refuses, so a file saved under the wrong name, or under none, reads as what it is. The path is UTF-8
as everywhere in Keel and reaches Media Foundation as UTF-16 through `base::pathFromUtf8`.

**ID3v2 tags.** A tag in front is stepped over to see what follows it: FLAC behind a tag is FLAC,
which Keel decodes itself (dr_flac skips the tag), and ADTS behind one is ADTS. When a tag runs past
the first 64 KiB of the file, which a picture in it makes likely, the bytes after it are read on their
own. Media Foundation's MP3 reader steps over a tag of any length (300 KB was tried); its ADTS reader
does not: on this machine it found ADTS behind a 2,010-byte tag and not behind 4,010 bytes, and such a
file is refused as `Corrupt`, never read as something else.

**Windows "N" editions** ship without Media Foundation until the Media Feature Pack is installed, so it
is never linked: a plug-in importing it would not load on such a machine at all. `mfplat.dll` and
`mfreadwrite.dll` are loaded with `LoadLibraryExW`, from System32 only, by the first call that wants
them, and six entry points are found with `GetProcAddress`. Without them every compressed decode, and
`checkSystemCodecs`, is `Unsupported` with the message "this Windows has no Media Foundation (an N
edition without the Media Feature Pack), so it cannot read MP3, AAC or WMA"; libraries that load but
lack an entry point have a message of their own. Once found, the libraries stay loaded: they are the
operating system's, and a host has usually loaded them already. For this `keel_audiofile` imports only
kernel32 and ole32 (`dumpbin /symbols`), and the test executable links no Media Foundation import
library, so a library that began to import one fails that link, as a direct `MFStartup` call did.
**NOT VERIFIED on an N edition**, which this machine is not: the tests stand in for one by loading
libraries under names that do not exist, and under a name that exists without the entry points.

**Threads and COM.** Nothing here is realtime: every entry point takes `const base::NonRealtime&` and
runs on the caller's thread, which a host owns. Each call joins the thread's COM apartment, or starts a
multithreaded one and ends it again. `CoInitializeEx(COINIT_MULTITHREADED)` answers
`RPC_E_CHANGED_MODE` on a thread the host already made single-threaded; Media Foundation works there
too, so the call proceeds and leaves that apartment alone. `CoUninitialize` runs only when the call's
own `CoInitializeEx` succeeded (`S_OK` or `S_FALSE`). `MFStartup(MFSTARTUP_LITE)` and `MFShutdown` are
paired within every call, after every Media Foundation object is released, so nothing is left started
when a call returns. A test decodes on a thread with no apartment, in a single-threaded apartment and in
the multithreaded one, and checks that each thread is left as it was.

**Tests.** `keel/audiofile/tests/system_codecs_test.cpp` writes a stereo tone (440 Hz at half scale
on the left, 660 Hz at a quarter on the right, 2 s at 44.1 kHz) with Media Foundation's own encoders -
AAC in MPEG-4 and in ADTS, WMA, and MP3, which is skipped rather than failed on a Windows without that
encoder - and decodes each through `decodeFile`: the rate, the channels, the length (the tone's frames
plus at most a tenth of a second, more than any of these codecs' priming and padding, with the stated
length held to the same), each channel's pitch (its own frequency at least 40 dB above the other
channel's in a Hann-windowed DFT bin; measured 83.3 to 98.6 dB) and its level (RMS over the tone's
length within 0.5 dB of what was written; measured within 0.03 dB). The rest cover sniffing and
garbage, the refusal from memory, cut files, both limit checks, a name with 音 (U+97F3), misnamed
files, ID3v2 tags, the three apartments, and a Windows without Media Foundation. Each of the sixteen
was seen to fail with the code it guards broken, and the files are written at run time, so the suite
carries no compressed fixtures.
