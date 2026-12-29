# ADR-0019: Spectral engine timing and the phase vocoder

Status: Accepted (2026-09-05)

## Context

M12 brings the frame-based engine (docs/SPECTRAL.md): an STFT that streams under arbitrary host
block sizes, a phase vocoder and operators, and the transforms they need. Three decisions shaped
it: how much latency a streaming STFT reports, how the phase vocoder keeps a sinusoid coherent
when its spectrum is held or moved, and whether the FFT stays in-house.

## Options

Latency:

- **A. `fftSize - hop`**, the figure most STFT effects report. Correct only when the host's
  blocks end on hop boundaries; with any other block size the output sample released at that
  latency still lacks its last frame, and the output would depend on the partition.
- **B. `fftSize - 1`**, the smallest latency at which every released sample is complete for
  every block size (frame_ring.hpp derives it). Costs `hop - 1` samples against A on hop-aligned
  hosts; keeps Keel's rule that a render is bit-identical under every block plan.
- **C. Adaptive**: report A and add an alignment delay when a block is not hop-aligned. The
  latency would change with the host's block size, and a plan change would move the output.

Phase coherence:

- **A. Free-running bins**: every bin's synthesis phase advances at its own estimated frequency.
  Simple; a stationary tone reproduces, but the bins of one lobe drift apart over time and the
  result is phasy, above all on a freeze.
- **B. Identity phase locking**: peaks advance by their own frequency, the bins of a peak's
  region keep their analysis phase relative to the peak. Coherent lobes; the relative phases
  must belong to the magnitudes being synthesised, so a held frame carries its phases and the
  relocating operators move phases with the bins.
- **C. Scaled phase locking** (Laroche & Dolson): B with the relative phase scaled by the
  frequency ratio for pitch shifts. Better for large shifts; more state per bin.

Pitch shift in the vocoder domain:

- **A. Bin-by-bin scaling** (`round(k · ratio)`): distorts the lobe of every sinusoid, which
  turned into a halved amplitude in the first test run.
- **B. Peak-region shifting**: each region moves as a whole by an integer offset so the lobe
  keeps its shape; frequencies scale by the ratio.

FFT:

- **A. Keep the M3 radix-2 transform** (6.5 µs for 1024 real points): a 2048-point stereo freeze
  at hop 512 would spend more in the transform than in the rest of the engine.
- **B. Own transform**: decimation in time over bit-reversed data, two radix-2 stages fused per
  pass, vector butterflies through the per-target kernels (interleaved complex data, one lane
  swap for the complex multiply), and the real transform as a half-size complex transform of
  (even, odd) pairs with a split. 4.5× faster at 1024 points with the same interface, no new
  dependency, room for a vectorised split and first pass later.
- **C. A vendored FFT** (FFTPACK derivatives, PFFFT): permissive licences exist, but the
  dependency policy prefers in-house DSP and the interface would leak the library's layout.

## Decision

Latency B, phase locking B (with the option to turn it off), pitch shift B, FFT B. The engine
processes channels in sequence; multi-channel task parallelism through `rt::TaskSet` is a
later addition because the handler already has a per-channel shape.

## Consequences

- Every product on the engine reports `fftSize - 1` and passes `keel-render --validate`'s
  partition test; the reference example does, in place too.
- Held and relocated spectra travel as (magnitude, frequency, phase) triples; an operator that
  moves bins must move the phases with them, or run with locking off.
- The FFT's per-target kernels make `dsp` depend on `simd`; the layering check accepts it (no
  cycle). The split and the first pass are scalar for now; docs/BENCHMARKS.md records the costs.
