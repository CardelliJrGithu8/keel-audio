# Spectral engine

The `spectral` module (Ring 3, ADR-0019) is the frame-based signal path of Keel: a streaming
short-time Fourier transform with a block-independent latency, a phase vocoder, operators over
the vocoder's magnitude and frequency arrays, sinusoidal resynthesis, and a sampler voice's pitch
shifter (§8). `examples/spectral_freeze` is the product that exercises the streaming path end to end
(CLAP, VST3, standalone). The fast transforms it rests on live in `dsp` (docs/DSP_DESIGN.md §5).

## 1. Frames, hops and the latency rule

`FrameRing` (one channel) collects input; whenever `hop` new samples have arrived a frame of
`frameSize` samples (the last ones pushed, zeros before the stream started) is *due*. The
synthesis frame of the same length is overlap-added into an output accumulator, and an output
sample is released only once every frame that contains it has been added.

The frame due at push count `t` covers input samples `[t - N, t)` (`N` the frame size). Output
sample `n` needs the frames at every multiple of `hop` in `(n, n + N]`; the last of them arrives
with input sample `n + N - 1`. The ring therefore releases output sample `n` as the sample at host
position `n + N - 1`: **the latency is `N - 1` frames regardless of how the host cuts the stream
into blocks**, so the output is identical under every block partition, the same guarantee that
docs/MODULATION.md §1 gives voices - on one condition, that the frame handler keeps what it writes
per channel for `FrameHandler`, or updates shared state once per linked frame for
`LinkedFrameHandler` (§2). A host that always delivers hop-aligned blocks could get away with `N - hop`; the
fixed figure is the price of partition independence.

`keel-render --validate` checks the property on a product built on the engine, but only with blocks
of at most 512 samples (fixed 512 against random 1 to 512). At a hop of 512 or more none of its
calls holds two frames of a channel, so it cannot see a handler that breaks the condition. Measured
with one vocoder shared by two channels at 2048/512
(`spectral_stft_a_vocoder_shared_across_channels_fails_the_partition_property`): fixed blocks of 512
and a random draw of blocks from 1 to 512 (the test's own draw, the validator's shape) agree in every
sample, and fixed blocks of 1024 differ from them in 61434 of 65536.

The sequence per block is: push until a frame is due or the input ends; pull the output that is
final (a due frame withholds the single sample that depends on it); when a frame is due, read it,
process it, write its synthesis frame, pull again. `Stft::process` runs that loop for every
channel with an in-place-safe order (a block never produces more than it has consumed, so input
and output may share a buffer).

## 2. `Stft`

`StftConfig{fftSize, hop, channels, analysisWindow, synthesisWindow}` builds per channel a
`FrameRing` and a `dsp::RealFft`, the two windows (`spectral::fillWindow`: periodic Hann,
Hamming, Blackman, Blackman-Harris, sine, rectangular) and the synthesis gain. Reconstruction is
weighted overlap-add: the synthesis frame is multiplied by the synthesis window divided by the
sum, over the overlapping frames, of analysis × synthesis window at that position, so an identity
handler reproduces the input exactly for every configuration `configure` accepts (tested to 2e-6
with random input in [-0.5, 0.5) on six window/hop combinations; the worst, Blackman-Harris into
itself at 1024/512, prints 2.980e-07 on the MSVC and clang-cl Guarded builds).

**Not every window pair can do that, and `configure` refuses those that cannot** (InvalidArgument),
leaving the engine inert - no rings, so `process` writes nothing until a configure succeeds, and
calling it there is a failed precondition, which aborts under the default handler in a checked
build - as a refused frame geometry always has:

- **The floor.** A frame position whose sum is at or below 1e-12 is carried by no frame, and the
  sample there cannot come back whatever the handler does. Before the refusal existed the gain there
  was set to zero without a word and every frame lost that sample; rectangular analysis into a Hann
  synthesis window at hop = N is one such pair. The comparison is signed and inclusive: the float
  periodic Blackman window's first value is a tiny negative number, so a test for an exact zero
  would let rectangular-into-Blackman at hop = N through, and a negative sum of any size is refused.
- **The bound.** The synthesis gain - the synthesis window over that sum - may not exceed 4 at any
  position. An identity handler cancels the gain exactly, but whatever a handler moves within the
  frame arrives where the analysis window had attenuated it and is multiplied by the gain. 4 is a
  margin, not a reconstruction limit: the largest gain of an accepted pair is 2.667 (Blackman-Harris
  into itself at hop N/2), the smallest of a pair refused by the bound is 12.5 (Hamming analysis at
  hop N, which an identity handler would still reconstruct - it is refused by policy), and any bound
  in that gap sorts Keel's windows the same way.

With Keel's six windows, every power-of-two frame from 4 to 16384 and every hop that divides it, the
rule accepts every pair at every hop up to N/2, and at hop = N only rectangular analysis into a
synthesis window that never reaches zero (rectangular, Hamming, Blackman-Harris); the two gains and
the sorting are printed and checked by `spectral_stft_window_rule_accepts_every_hop_up_to_half_the_frame`.
The rule belongs to synthesis, and a caller that runs the engine for analysis alone is held to it too;
nothing in the tree configures a refused pair.

The handler (`FrameHandler{process, context}`) is called once per channel per frame with the bins
(DC to Nyquist) and rewrites them in place; a null handler is the identity. Every call is
realtime-safe when the handler is; configuration allocates.

**A handler keeps what it writes per channel.** Calls for one channel arrive in frame order; the
order of calls across channels within one `process` call is unspecified. Today one call runs every
frame due in it for one channel before the next channel's first, so how the channels' frames
interleave depends on how many frames the host's block holds, and a handler that writes state shared
across channels gives output that depends on the block plan as soon as one call holds more than one
frame of a channel. State every channel only reads may change between `process` calls, as the freeze
example's controls do (§6). Measured with one vocoder shared by both channels at 1024/256
(`spectral_stft_a_vocoder_shared_across_channels_fails_the_partition_property`): blocks of 256 agree
with blocks of 1 in every sample and blocks of 300 differ in 29337 of 32768. With a vocoder per
channel, blocks of 1, 256, 300, 1000 and 4096 and a mixed plan with zero-length calls agree bit for
bit, and each channel is what it gives run alone
(`spectral_stft_two_channels_are_identical_under_every_block_partition`). The order is deliberately
not a promise: parallel channels (ADR-0019) may change it. A decision linked across channels for
the same frame uses the separate linked entry point below; the legacy call order stays intact.

**The channels move in lockstep** (a promise since 2026-09-27, asked by Velocity Magnet): within one
`process` call every channel handles the same frame indices, so channel c's frame k never falls in a
different call from channel d's frame k. It holds by construction - every channel is handed the same
frames and the rings are built and reset together - and neither change above would break it. What it
allows is a decision across channels one hop late: with calls of at most `hop` samples a call holds at
most one frame per channel, and a handler that writes its channel's frame-k summary into slot k mod 2
and reads the other channels' frame k − 1 from slot (k − 1) mod 2 sees the same values whatever order
the channels run in. `spectral_stft_the_one_hop_late_pattern_is_the_same_under_every_plan_of_at_most_one_hop`
holds it at 1024/256 with two channels of different input: plans of 1, 37, 255 and 256, a mixed plan
with zero-length calls and random lengths up to 256 agree bit for bit, and identical inputs come out
identical on both channels. Both ways of getting it wrong are in the same test and fail: one slot per
channel makes the channels differ in 15361 samples under dual mono, since the channel that runs second
reads its neighbour's frame k, and calls of 1000 frames differ from calls of 1 in 30722 samples, since a
channel reads a neighbour that has not reached that frame yet.

### Same-frame linked decisions (2026-10-07, ADR-0057)

`Stft::processLinked(in, out, frames, LinkedFrameHandler{process, context})` calls its handler once
per frame with `std::span<const std::span<dsp::Complex>>`. The outer span has every configured
channel in configuration order; each writable inner span holds that channel's DC-to-Nyquist bins
for the **same** analysis frame. All channels are analysed before the callback and synthesized
after it. A shared mask can inspect both channels before deciding what to write, with no extra
hop of decision delay and no restriction that a call be shorter than a hop. Null is identity.

The engine advances all rings to each frame boundary, drains final output, analyses all channels,
calls the handler, synthesizes them and drains again. Its latency stays `fftSize - 1` and
`framesProcessed()` still counts channel-frames, not callback invocations. Zero-length calls touch
no input/output pointers and call no handler. Both entry points can alternate at call boundaries:
their rings finish each call in sync. That does not make arbitrary handler-state changes click-free.
State and controls must still follow the signal timeline for partition-independent output.

Configuration allocates one contiguous bins slice per channel plus the list of spans; against the
legacy engine this adds `(channels - 1) * (fftSize / 2 + 1) * sizeof(dsp::Complex)` bins bytes and
`channels * sizeof(span<dsp::Complex>)` view bytes. Time-domain scratch is one reused frame.
The spans are refreshed at each frame, so default-copying or moving the engine keeps ownership
with that engine's own buffers. Reset and reconfigure retain the existing lifecycle contract;
refusal leaves both paths inert and diagnostics/writes follow the existing precondition rule.

Linked processing and the new callback type carry `KEEL_RT`; legacy callbacks need no new annotations.
The handler must use bounded, preallocated work without locks or I/O. Spans and bins are borrowed
only during the callback: never retain them, reenter the engine or call its lifecycle functions
there. Same-channel in-place buffers work; cross-channel overlapping buffers and simultaneous
use of one engine do not. Class layout changes require a complete framework/consumer rebuild.
No state schema, product identity or dependency changes are involved.

`keel/spectral/tests/linked_stft_test.cpp` is a compiled consumer example: a shared, stateful mask
reads all current channel powers and advances one history per bin once per frame. The eight
cases compare one-sample, hop, 300/1000/4096/whole, mixed zero and random plans, with 1/2/3 channels
and three geometries. Identity matches the legacy path bit for bit; copying the current peer's
bins into a silent channel reconstructs that peer, which also catches synthesis before the callback.
Dual mono, anti-phase, permutation and peer-influence relations test linkage itself, rather than
only partition agreement. A channel-only inverse control passes the partition shape but fails to
respond to its peer. Copy/move after source destruction, reset/reconfigure/refusal, separate
buffers and a native realtime probe cover lifecycle and guard behavior. No product is opted in
by this slice and these checks do not establish a product's stereo quality or host compatibility.

## 3. `PhaseVocoder`

Per channel: `analyse(bins, magnitude, frequency)` turns a frame into magnitudes and true
frequencies in bins, from the phase advance since the previous analysed frame (the deviation
from the bin's expected advance `k · hop / N` turns, wrapped, scaled by `N / hop`);
`synthesise(magnitude, frequency, bins, relativePhase)` turns magnitudes and frequencies back
into bins with phases accumulated at those frequencies, so a held or altered spectrum keeps
evolving coherently. Phases are kept in turns; synthesis uses `dsp::fastSin/fastCos`.

Identity phase locking (on by default): peaks are local maxima, regions run from the minimum after
the previous peak to the minimum before the next; a peak advances by its own frequency and every
other bin of its region takes the peak's synthesis phase plus its own analysis phase relative to
the peak's. That keeps the lobe of a sinusoid coherent from frame to frame (less phasiness on
freeze and pitch shift). The relative phases must belong to the magnitudes being synthesised: a
held frame passes the phases captured with it, and relocating operators carry the phases along.
A stable tone through analyse → synthesise comes out at its frequency within 0.1 bin and its
amplitude within 5 %, locked or unlocked.

The locking rule assumes the spectrum keeps its structure: that a region's bins still belong to
the sinusoid whose lobe they were analysed as. That holds for freeze and pitch shift, which it was
built for, and breaks where an operator has merged components from unrelated parts of the
spectrum into one region. Velocity Magnet measured it on 2026-09-19 (their EXP-M004, D-014): on a
noise burst locking is worth 1.15 dB of coherence across the 75 % overlap; on 48 merged inharmonic
partials it invents a phase relationship between bins that never shared one and manufactures a
partial nothing was aimed at, at a cost of 3 dB. So the choice is per region, not per vocoder,
and `synthesise` takes it per bin: `lock`, one flag per bin, true for a bin that follows its
region's peak and false for one that runs free at its own frequency. An empty mask locks every bin,
which is locking as it was before the mask, and the mask is read only while `setPhaseLocking` is on.
`assignRegions(magnitude, peakOf)` - the function `synthesise` itself uses - gives a caller the
regions to score, the peak bin of every bin's region, so a mask built from it addresses exactly the
regions the vocoder will lock. Measured: a mask of all true renders bit for bit as no mask, a mask
of all false bit for bit as locking off, those two differ, and a mask true only across a tone's lobe
matches neither and still reproduces the tone. Which measure tells a merged tonal region from a
noise-like one is docs/reviews/2026-09-19-region-criterion.md.

One rule a caller must keep, from Velocity Magnet's first use (their EXP-M005, 2026-09-19): a mask that
varies *within* a region tears the lobe — half its bins lock to the peak's phase and half run free at their
own frequencies — and on four partials collapsed onto one frequency that came out worse than either extreme
(output-to-input rms 0.23 against 0.64 fully locked and 0.94 fully free). A caller that does not intend that
gives every bin of a region its region peak's verdict, which `assignRegions` on the magnitudes being
synthesised makes cheap. Per bin stays the primitive because a caller may intend the tear.

**The synthesis phase starts from the analysis phase** (explicit since 2026-09-19). On the first frame
after `configure` or `reset` every accumulator takes the analysis phase, the output takes the phases
passed, and nothing advances; from then on each bin advances by its frequency, and since a frequency is
the wrapped phase advance per hop, an unmodified spectrum comes out with exactly its own phases: the
identity reproduces the input to the sample after the latency, and two channels keep whatever
relationship they had. Before, the seed was an accident: the accumulators started at zero, and the first
frame's frequency, measured against a previous phase of zero, carried the bin's absolute phase into the
accumulator (`binsPerTurn · hopTurns = 1`) — so the identity held, which Velocity Magnet measured on the
old code (an anti-phase pair 130 dB down, locked or free) after this document had first claimed it
collapsed; what the accident did not cover was a first frame that was shifted or scaled, whose seed was
a scaled phase. The defect they found (their EXP-M006: the same pair level with its side the moment a
region was relocated, correlation −1 → above 0.9; independent noise in the two channels correlating to
0.46) was the relocation alone.

**Silence is a first frame too, bin by bin** (since 2026-09-27). A bin that is exactly zero has no
phase — `atan2(0, 0)` is a convention, and the signed zeros of negated silence give ±π — so two rules
follow. A bin with no phase in the previous analysed frame (after `reset`, or after a frame in which it
was exactly zero) has no phase advance to measure, and its frequency is its own centre. An output bin
whose last synthesised magnitude was exactly zero, rendering a source with no phase history, starts
again from the phase passed, as every bin does on the first frame. It takes both: the accumulator
belongs to the partial, and an output bin left empty by a moving partial says nothing about a partial
that moved rather than fell silent. The first version keyed on the output bin alone, and Velocity
Magnet caught it before it landed: their attraction starts every output at zero and fills only where
partials land, so it restarted gliding partials in running audio, and on their factory presets it moved
18 of 19 fingerprints (band changes up to 6.7 dB, output level up to 1.06 dB) and would have rewritten
three recorded experiment results. `spectral_a_partial_moving_into_a_bin_left_empty_keeps_its_phase`
holds a partial moved to an emptied bin every frame to its moved frequency: none of a turn off, and up
to half a turn with the first version's rule. Before, both were measured against a phase of zero,
and the same accident as the first frame's covered the identity but nothing that moves frequencies: x
and −x came out of silence with estimates two bins apart (half a turn at a quarter-frame hop), and a
scale of 1.5 carried that into the output as three quarters of a turn. Measured by
`spectral_an_anti_phase_pair_scaled_after_silence_still_cancels`, 400 Hz against its negation after
24000, 24200 and 24400 samples of silence: a mono sum 0.997 to 1.24 of the side before, and 2.8 to
4.1 × 10⁻⁶ after, against Velocity Magnet's bound of 10⁻⁴. They found it (their D-080 and D-083): in a
host the material always starts after silence, and on their engine the mono sum reached 0.41 to 0.75
of the side with their tracker and up to 1.00 without it, the two channels then in phase. The second rule
keys on what is synthesised as well as on what was analysed, so a held frame, never silent, keeps
evolving while the live input under it falls silent and returns: keyed on the analysis, a freeze would start again at a
released key, and `spectral_a_frozen_frame_does_not_hear_the_live_input_fall_silent_and_return` saw
34877 of 40000 frozen samples change with that design injected, and none with this one. Only exact zero
counts: a noise floor at any level keeps
its phase history. What it changes for a product: output after exact digital silence, and nothing a partial
that keeps sounding does, wherever an operator moves it. The identity after silence was right before and still is
(`spectral_an_unmodified_spectrum_after_silence_reproduces_its_input`, an error of about 10⁻⁵).

**The accumulator belongs to the partial, and a relocation carries
it**: the accumulator is the input bin's, the bin the partial was
analysed at, and `synthesise`'s `from`, one entry per output bin, names the input bin whose partial each
output bin renders — that accumulator advances by the output frequency and is written back, so the phase
follows the partial wherever an operator puts it, frame after frame. `shiftSpectrum` and `scaleSpectrum`
write the map (`fromOut`, `PhaseVocoder::kNoSource` where nothing landed), and a product's own relocating
operator writes its own. Without the map a moved partial takes the destination bin's accumulator — the
phase of whatever was there — and a stereo pair collapses towards mono; with it the pair keeps its
relationship. The test is the fixture they gave: an anti-phase tone over independent noise in each channel,
shifted ten bins after eight frames — mono over side below −26 dB with the map, above −10 dB without,
locked or not.

**Several input bins landing on one output bin** is a merge, and `to` — one entry per input bin, the output
bin it landed on, `kNoSource` for nowhere; the operators write it as `toOut` for every moved bin — is what a
merge needs. With it, every input bin that landed somewhere leaves the frame with the phase of the bin it
landed on, so the contributors of a merge become one partial and whichever of them the operator names next
frame continues without a jump; and an output bin keeps last frame's source while that source still lands
on it, so the output does not jump when the strongest contributor changes. Without `to` only the named
source's accumulator is written and the other contributors go stale, which Velocity Magnet measured as about
1 dB on dense merged material (three partials collapsed onto one target: rms out over in 0.96 → 0.55 with
the map alone). The unit test: two input bins landing on one output bin with the winner alternating every
frame — with `to` the output's phase advances by its frequency to 10⁻³ turns every frame; without it the
jump exceeds 0.05 turns whenever the winner changes. Velocity Magnet's product-level rows (N partials
collapsed onto one target, translated and unlocked, rms out over in; before the maps, with `from` alone,
with `to`): N = 2 0.908 → 0.863 → 0.863; N = 3 0.960 → 0.549 → 0.917; N = 4 0.935 → 0.783 → 0.783 — the one
case whose winner alternated is repaired and the two whose winners were stable do not move to four figures,
which is the shape the diagnosis predicts. **What remains on dense relocated material is not explained**
(their sixteen-note field: −0.08 dB before the maps, −0.37 dB with both). A first version of this paragraph
named *takeover* — a newcomer replacing a partial that left a bin — as the mechanism; Velocity Magnet then
counted takeovers across a sweep of their response control and found the count rising fourfold while the
loss fell 0.8 dB, so the count predicts nothing, and that sentence is withdrawn. What is measured, on the
vocoder alone with concentration held at one partial per destination and a takeover forced every frame
(`spectral_a_takeover_costs_by_the_phase_between_leaver_and_newcomer_not_by_count`): a takeover's cost is
set by the phase between leaver and newcomer, from none at half a turn (the newcomer continues the leaver's
progression) to near-total cancellation at none, a quarter turn between. A count cannot predict a loss
whose per-event size runs from nothing to everything; a predictor would sum 1 − cos of that phase over the
takeovers, and whether takeover or concentration carries their remainder is open until a fixture holds
one fixed on their material. One design call stands regardless: re-seeding a newcomer to the bin's ongoing
phase would buy level by giving every churned partial the leaver's image for good, which is the rule that
collapsed stereo, so the vocoder does not do it. An input bin rendered nowhere takes its analysis phase, so
a partial dropped for a frame returns from where it is rather than from where it was left. Velocity Magnet
then applied the predictor to their material and it equalled the count to within 2 % at every response
setting — the phases at takeover are uniform there, unrelated partials meeting — so their remainder lies
elsewhere. They then ran the experiment that settles it — sources of 6, 12, 24 and 48 partials into the
same field at response 0, with a control at attraction 0 — and it is concentration: at 12 against 24
partials the takeover rate is matched within 5 % while the captured count more than doubles and the loss
grows 0.71 dB, monotonically across the four sources (−0.59, −1.02, −1.73, −2.14 dB) against 0.04 dB of
spread in the control. The remainder the maps cannot return is the cost of rendering one partial where
the input had several, which no accumulator rule returns and none should; whether it is audible is a
listening question, and nobody has listened. `synthesisPhase()` reads the
accumulators, one per input bin, for a product measuring what its relocations do to phase; for an
unmodified spectrum they equal the analysis phases modulo one, which the suite asserts.

Velocity Magnet's rows, measured on their engine (2048/512 Hann, translated region map, attraction 1.0)
before (`d699e15`) and after (`061a09e`) the map: an anti-phase 400 Hz pair, mono sum against the side,
locked −0.0 → −129.6 dB, free −0.0 → −134.4 dB; independent noise per channel, output correlation for an
input correlation of 0.00, locked 0.463 → −0.018, free 0.331 → −0.023. The control that caught the wrong
account: at attraction 0, where nothing is relocated, the pair reads −129.9 dB locked and −134.8 dB free
on both builds — the repair is specific to relocation, and a fixture that only shifts cannot tell the two
builds apart on that row.

**A weak claim does not hold a bin** (since 2026-09-27). With `to`, an output bin keeps last frame's source
while that source still lands on it, and until 2026-09-27 every claim counted, however weak. Velocity Magnet
found what that costs (their EXP-M036). Raise their attraction from zero and a partial's lobe moves onto bins
that were rendering themselves (its own sidelobes, the floor) and still claim themselves. Each of those output
bins kept its own weak bin as its source, so the lobe came out with those bins' phase histories, out of shape
and quieter for as long as it stayed there: 11.24 dB in their lab (400 Hz pulled to 500 Hz) and 5.14 dB in
their shipped plug-in.

A claim now counts only if the input bin's magnitude is at least `landingShare()` of the magnitude of the
source `from` names for the bin it lands on. A claim under that counts as landing nowhere: it cannot hold the
bin, and the input bin takes its analysis phase. The named source itself is never released.

The default share is a quarter, the middle of the range their sweep found flat on every measure:
- the step is fixed from 0.05 up;
- from 0.05 to 0.35, the merge benefit `to` gave them stays within 0.16 dB of counting every claim;
- it costs from 0.5, and at 0.75 three partials moved onto one target lose 2.8 dB.

A share of 0 restores the old rule. The weights are the magnitudes of the frame the operator moved:
`synthesise`'s `sourceMagnitude`, one entry per input bin. A held frame passes its own (the freeze example
does). Without it the vocoder uses the last analysed frame's, which for a live relocation is the same frame.

The rule is Velocity Magnet's to the sample: their product released weak claims itself before synthesis.
`spectral_the_vocoder_weighs_claims_to_the_sample_as_velocity_magnet_released_them` runs a copy of that release
into a vocoder that counts every claim, against the vocoder weighing the claims itself. About 1,040 claims are
released on a pure tone and on the same tone over noise, and no sample differs. With the share injected a
thousand times smaller, 20,224 of 24,576 samples differ.

Measured on the vocoder alone by `spectral_a_partial_moved_onto_bins_that_claim_themselves_keeps_its_level`: a
pure tone at bin 100.3 whose lobe moves 20 bins up at frame 16, phase locking off as in their fixture, compared
with the same move from the first frame.
- **Counting every claim: −14.17 dB,** the same for moves of 20, 40 and 80 bins. The bins it lands on hold its
  own far sidelobes, whose phases do not alternate the way a lobe's do.
- **Weighed: 0.000 dB.** Without `to`: 0.000 dB.
- **Over noise 56 dB down:** 0.17, 6.70 and 0.11 dB for the three moves, set by the noise's phases where the
  lobe lands.

`spectral_a_held_frame_weighs_its_claims_by_the_magnitudes_held_with_it` moves a held frame over a live input
that has fallen silent. Weighed by the held magnitudes the loss is 0.000 dB; weighed by the silent live frame's
it is −14.17 dB, since those weigh nothing.

What it changes for a product: only for a caller that passes `to`. On 2026-09-27 those were Velocity Magnet
and the freeze example. Velocity Magnet sets its lab's share to 0 to keep its recorded experiments, and drops
its own release. A Moment In Time's lens passes no maps, and Spectral Scrambler has a phase vocoder of its own.

What it does not explain: the long memory of a first frame that Velocity Magnet measured (their D-085).
Without `to`, frame 1 leaves no trace, but frame 200 is remembered with or without `to`, and they found no
trend with the share.

**An unmodified spectrum does not drift from its input with time** (since 2026-09-27). Velocity Magnet's K-9:
their engine at attraction 0, 2048/512 at 48 kHz, nulled against the delayed input at 1.5 × 10⁻³ after one
second at 8 kHz and 1.5 × 10⁻² after ten, growing linearly. At 12 kHz, exactly bin 512, it read 10⁻⁷ at both
times. It is inaudible alone, but their dry path at Mix below 100 is exact, so a steady partial combs
slowly against it: an 8 kHz partial reaches half a cycle in about half an hour.

The cause was three float roundings, each the same every frame for a steady tone, so their errors added up.
They found the first; the other two were found here.
1. A frequency is a float in bins: at bin 341 of 2048 it resolves 3 × 10⁻⁵ of a bin, and `k + deviation`
   lost the deviation's low bits the same way every frame.
2. The analysis subtracted the expected advance as a float of 85.25 turns at that bin, which lost them again.
3. The synthesis added `frequency × hop` to the accumulator in float.

The fix:
- `analyse` measures each advance as far as the phase that the frequencies it has already returned imply.
  It keeps, per bin, how far that implied phase lags the measured one, and makes it up in the next
  frequency. Each rounding is therefore carried forward instead of repeated.
- The expected advance is a fraction of a turn, exact from a per-bin table.
- `synthesise` accumulates in double.

An unmodified bin now stays within half a float step of its frequency, times the hop, of its input, however
long the input lasts. The frequencies `analyse` returns differ from the old ones by at most about that
step.

`spectral_an_unmodified_spectrum_does_not_drift_from_its_input_with_time` is their fixture on the plain
identity: sines at 1, 8 and 12 kHz for 11 s, locked and free, the error over 8192 samples at 1 s and 10 s.

| Tone | Before, 1 s → 10 s | After, 1 s → 10 s |
|---|---|---|
| 1 kHz | 1.69 × 10⁻⁴ → 1.67 × 10⁻³ | 8.7 × 10⁻⁷ → 9.0 × 10⁻⁷ |
| 8 kHz | 1.52 × 10⁻³ → 1.50 × 10⁻² | 6.7 × 10⁻⁶ → 7.1 × 10⁻⁶ |
| 12 kHz | 1.03 × 10⁻⁷ | 9.0 × 10⁻⁸ |

The before column matches their engine's numbers to within 1 %. Locking on grows the same way before and
stays flat after. A one-off run of 61 s read, at 8 kHz, 6.7, 7.1, 7.1 and 6.7 × 10⁻⁶ at 1, 10, 30 and 60 s, and
1.1 × 10⁻⁵ throughout at 17 kHz. The identity after silence tightened from about 10⁻⁵ to 2.5 to
7.8 × 10⁻⁷.

It costs time on the analysis:
- About 1.5 ns a bin. The freeze example's live path, which only analyses, went from 35.6 to 38.7 µs per
  stereo block of 512, and the locked vocoder from 13.55 to 14.5 µs a frame at 1024/256.
- The unlocked vocoder got faster, 15.2 to 13.1 µs. Why is not established: the synthesis's double
  arithmetic is the likely reason, and it was not isolated.
- These were measured old against new, alternately, on a quiet machine. The six rows were merged into the
  Release baseline with that reason.
- Variants that cost more were measured and dropped: a folded truncation in place of `floor`, whose branches
  mispredict on phases, and an expected advance carried from bin to bin, which chains the loop.

With phase locking on, a bin that switches between following a peak and being one is re-placed from that
peak. Over many switches this can walk very slowly. A steady tone does not switch, so it is not affected.

## 4. Operators

Pure, realtime-safe functions in `operators.hpp`:

- `applyMask(bins, gain)`: per-bin gains on the complex bins.
- `shiftSpectrum(magnitude, frequency, [phase], offsetBins, …out)`: a frequency shift; every bin
  moves by the rounded offset, frequencies by the exact offset.
- `scaleSpectrum(magnitude, frequency, [phase], ratio, …out)`: a pitch shift; every spectral
  peak's region moves as a whole by the integer offset that puts the peak at `peak × ratio`, so a
  sinusoid's lobe keeps its shape and relative phases (scaling bin by bin distorts the lobe and
  costs amplitude, which is how the first version failed its test); frequencies scale by the ratio.
- `morphSpectra(a, b, mix, …out)`: magnitudes interpolate linearly, frequencies weighted by the
  magnitudes so a bin silent on one side keeps the other's frequency.

Where relocated bins meet, magnitudes add and the strongest contributor sets the frequency, the
phase and the map entry: the phase-carrying overloads take `fromOut`, one entry per output bin, and
write for each the input bin that set it (`PhaseVocoder::kNoSource` where nothing landed), which is what
`PhaseVocoder::synthesise`'s `from` takes so that a moved partial continues its own synthesis phase; and
`toOut`, one entry per input bin, where every moved bin landed, winner or not, which its `to` takes so
that a merge's contributors leave with one phase (§3). A freeze is not an operator: a product captures
magnitude, frequency and analysis phases when it engages and synthesises them every frame (the example
does exactly that).

## 5. Sinusoidal resynthesis

`pickPeaks(bins, threshold, out)` returns the local maxima above the threshold with parabolic
interpolation on the log magnitude (frequency in bins, magnitude, phase), strongest first.
`OscillatorBank` renders the hop between frames: `setTargets(peaks, amplitudeScale)` continues
the running partial nearest in frequency (within one bin) towards each peak, starts unmatched
peaks silent at their phase and fades partials without a peak out; `render` interpolates
amplitude and frequency linearly across the hop. Two tones in one frame come back within
0.1 bin and 10 % of their amplitudes after the fade-in.

## 6. The spectral freeze example

`examples/spectral_freeze`: an effect over a 2048-point frame at hop 512 (latency 2047), stereo
or mono, parameters `freeze.freeze` (boolean), `freeze.mix`, `freeze.shift` (semitones,
peak-region scaling) and `freeze.gain`. Unfrozen and unshifted the live frame passes through
untouched, so the product is the identity delayed by its latency; frozen, each channel holds the
frame captured when the freeze engaged and the vocoder re-synthesises it, mixed with the live
frame in the spectral domain (no separate dry delay). A shift relocates the frame with both maps,
and its landing claims are weighed by the magnitudes of that frame, held or live (§3). Controls are read on the absolute control
grid (interval 64) and the STFT chunks follow the grid segments, so a render is bit-identical
under every block plan and in place; the tests hold a tone after its input stops, shift it an
octave, and compare fixed, random and pathological plans exactly.

## 7. Costs

See docs/BENCHMARKS.md and STATE.md: the real FFT per size, the STFT round trip per hop, the
vocoder per frame (plain and locked), the oscillator bank with 64 partials, and the freeze
product per block live, frozen and shifted. Everything runs with zero allocations in Guarded.
The voice pitch shifter (§8) has no benchmark yet.

## 8. The sampler voice's pitch shifter

`voice_shifter.hpp`: `ShifterContext` and `VoiceShifter` move the pitch of an already-rendered
buffer without changing how fast it plays, which is what a sampler voice needs to transpose a
sound and keep its length. Promoted on 2026-09-25 from Spectral Scrambler's engine at 5479559d
(`products/spectralscrambler/engine/`, its `voice_shifter.*`, `spectrum_fft.*` and the parts of
`spectral_ops.hpp` the shifter calls), because the owner chose to have A Moment In Time play on the
same engine for its Preserve and Preserve + Formant pitch modes, with one copy shared through Keel
(Spectral Scrambler's docs/KEEL_AUDIT.md 2.9). Spectral Scrambler's own copy is the product's to
retire: it checks its output against this one on the voice_shifter tests' inputs and then moves.

**What it does.** A voice reads its source through a Hann window at 75 % overlap, resampling as it
reads (`sourceStep`, for a source at another rate), and finds every partial by climbing to the
nearest local maximum of the magnitudes and refining it on the log magnitude. Each bin then moves by
its partial's fractional shift, `peak × (ratio − 1)` bins: its lobe is laid onto eight sinc taps
around the new position, and one phase accumulator per partial advances by the shift in quarter
turns per hop, which is exactly the phase rate of a partial at the new frequency. Bins below
~32 Hz stay put. Formant mode then pulls the shifted spectrum's 24-band envelope back to the
source's, so the pitch moves and the resonances stay. The synthesis is overlap-added with the
coherent Hann divisor 1.5. There is no added latency: at note-on the voice primes three hops read
from before the start position, so the first sample out is the one at the start. It is not the
vocoder of §3: it has its own relocation and its own accumulators, it reads a stored buffer rather
than a stream, and a voice pulls one output sample at a time; every hop-th pull runs a frame (two
FFTs per channel) and the others copy.

**The contract**, stated in the header:
- A `ShifterContext` is shared scratch at one analysis length, used by one thread, one voice at a
  time. No call leaves anything in it, so voices may take turns on it in any order, down to one
  sample each. It stays at one address and is not reconfigured while a voice holds it.
- A `VoiceShifter` holds a view of its source (`audio::View<const float>`, which is why `spectral`
  depends on `audio`) for the life of the note: the samples must stay alive and unchanged until
  every voice on them has stopped.
- `configure` allocates and takes the `NonRealtime` token; `start`, `seek` and `pullFrame` are
  `KEEL_RT`. For clang-cl to verify them, `dsp::Fft` and `dsp::RealFft`'s `forward` and `inverse`
  carry `KEEL_RT` too; without it clang-cl rejects the shifter (`SpectrumFft::forward` calls
  `RealFft::forward`), and with an allocation injected into `pullFrame` it rejects that.
- Not checked, as in the product: `configure` runs on the voice and the context before `start`,
  the sample rate is positive, and positions and steps are finite. Outside those the behaviour is
  undefined; a NaN position, for one, reads outside the source.

**The analysis length** trades time resolution against frequency resolution and nothing else. At
44.1 kHz (the tests): with 2048 samples (`kMaxFftOrder`, Spectral Scrambler's "Smooth") a drum
hit's pre-echo is 17.1 times the source's own, 41.2 Hz up a fifth lands 1.18 cents flat, and 220
and 300 Hz an octave up land within 0.24 Hz; with 1024 (`kMinFftOrder`, "Sharp") the pre-echo is
3.39 times, the same 41.2 Hz lands 94.8 cents flat, and the pair lands 65 Hz off.

**Tests** (`keel/spectral/tests/voice_shifter_test.cpp`): the eight cases that came from Spectral
Scrambler (pitch moved and speed kept at ratios 2, 0.5 and a fifth at both lengths, no onset delay,
ratio 1 transparent, formant mode, and the three Smooth-against-Sharp costs above, plus
start/seek/pull under the realtime guard), each printing the value the product's own test prints,
and two for the contract: a seek is sample for sample a fresh start at that position, and two
voices taking turns sample by sample on one context each play what they play alone. Every check
was seen to fail under an injected fault (2026-09-25). An eleventh case came from the framework
session's own fault: with the source read snapped to a sample instead of interpolated, all ten
passed, because every one reads whole samples at step 1. The new case plays a 440 Hz sine
recorded at 48 kHz on a 44.1 kHz voice from a fractional start, at ratio 1, and compares the
output with the source read between its samples: a residual of -70.4 dB, against -29.6 dB with the
read snapped, at either length.

**Sample identity with the product's copy** (2026-09-25, MSVC Guarded and clang-cl Release): one
executable linked both copies, the product's engine as its own target builds it and Keel's, and
compared every output float bit for bit. The inputs were every shift the voice_shifter tests make,
the realtime case's calls (one voice carried across both lengths, formants off and on, and a seek),
and a sine sweep, white noise, a harmonic tone and a stereo source at another rate, each at ten
ratios from 0.25 to 3, formants off and on, both lengths, with a seek mid-note: 183 notes,
19,452,000 samples, none different, on both legs. The same comparison with the output gain moved
by one ulp found 18,073,022 different (MSVC Guarded). The copied function bodies are also token for
token the product's, apart from names and one kind of statement. The framework session then found
that the fuzz preset could not build `keel_spectral`: under its instrumentation the effect analysis
cannot see through `std::fill`, and the shifter's `KEEL_RT` paths used it (six errors, the lesson
in docs/CLAUDE_ARCHITECT_BRIEF.md §11). Those `std::fill` and `std::copy` calls are plain loops
now, and the fuzz preset builds the module. After that change the framework session ran a
comparison of its own, written apart from the first: four sources (a sweep, noise, a harmonic tone,
a stereo source at 48 kHz played at 44.1 kHz), eight ratios from 0.25 to 3, formants off and on,
both lengths, a fractional start and a seek mid-note. That was 128 notes and 10,584,000 samples,
none different, on MSVC Guarded and on clang-cl Release. With the output scaled by 1.0000001 it
found all 10,584,000 different.

**Added for A Moment In Time** (2026-09-25, asked with its measurements; each is additive, and a voice
that never calls them plays what it played before, which the identity comparison above confirmed again
afterwards: 10,584,000 samples, none different):
- `wrap(frames)` moves the read position and keeps the overlap-add and the phase accumulators, so a
  held key loops without the fresh start `seek` makes. `readPosition()` says where the next analysis
  window starts, which is where a voice decides to wrap. On a periodic loop with a periodic extension
  beyond its end, wrapping back by the loop's length whenever the next window would start past the end
  plays sample for sample what a source long enough never to wrap plays: 15 wraps in three seconds and
  none of 132,300 samples different, at both lengths, formants off and on. The same joins taken with
  `seek` change 124,107 samples, with steps up to 1.89 against 0.12 in the continuous note.
- `setPitchRatio(ratio)` applies from the next frame and keeps the phases, for a pitch wheel. A glide
  of 32 steps up a whole tone: the largest step between samples is 0.0186, against the tone's own
  0.0176 at the top, and the level holds within 0.064 ((max - min) / mean over 12 ms windows).
  Restarting at each step instead steps by 0.66. A phase restarted at each step does not show as a
  step, because the overlap-add crossfades it; it shows as that level swing, 0.36, which the test holds.
- `setFormantsKeepLevel(true)` scales each formant-matched frame back to the energy the shifted frame had
  before the match. Moment measured formant mode's level swinging with the material, from -24 to
  +6 dB against a plain shift. Kept, it follows the plain shift: a 220 Hz sine an octave up goes from
  -16.55 to -1.35 dB, and the resonant tone of the tests from +4.31 to -0.01 dB, with the loudest
  component unmoved. The sine's residual is likely overlap-add losing what the match made incoherent
  from frame to frame (not measured). Off by default.

**Kept as it was** (the product's behaviour, for the products to decide on):
- Each channel's partials are located on that channel's own magnitudes, so a stereo source's
  channels are shifted independently.
- Formant mode changes the level. Output over source RMS, at 2048: a stationary 110 Hz tone of 24
  partials an octave up, 0.9986 plain and 3.625 with formants (+11.2 dB); the smoke test's stereo
  signal down a fourth, 1.067 and 3.081. Not listened to.

## 9. Not yet

Multi-channel frame parallelism through `rt::TaskSet` (channels are processed in sequence);
time stretching (a hop ratio between analysis and synthesis); frequency-domain morphing between
two live inputs as a product; a vectorised real-split and first pass in the FFT; the spectral-grain
hook for `grains`.
