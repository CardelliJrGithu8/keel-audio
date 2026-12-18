# Research snapshots

Dated measurement records behind the documents that cite them. Each directory keeps its README, the
experiment definition where one was written, and small summary, validation and source-hash files.
Raw logs and signal captures are not kept in git.

| Directory | Cited by |
|---|---|
| [adaa-2026-09-11](adaa-2026-09-11/README.md) | docs/NONLINEAR_DSP.md, ADR-0030 |
| [curves-2026-09-12](curves-2026-09-12/README.md) | docs/PIECEWISE_WAVESHAPING.md, ADR-0036 |
| [cubic-2026-09-12](cubic-2026-09-12/README.md) | docs/CUBIC_WAVESHAPING.md, ADR-0037 |
| [oversampling-2026-09-12](oversampling-2026-09-12/README.md) | docs/OVERSAMPLED_WAVESHAPING.md, ADR-0038 |
| [rate-2026-09-12](rate-2026-09-12/README.md) | docs/RATE_CONVERSION.md, ADR-0033 |
| [pitch-2026-09-12](pitch-2026-09-12/README.md) | docs/STREAM_SAMPLER.md, ADR-0034 |
| [crossfade-2026-09-12](crossfade-2026-09-12/README.md) | docs/STREAM_SAMPLER.md, ADR-0035 |
| [snapshot-publication-2026-10-03](snapshot-publication-2026-10-03/README.md) | ADR-0007's amendment of 2026-10-03, STATE.md |

These are research records, not the benchmark baselines in `benchmarks/baselines/` that the
regression policy compares against (docs/BENCHMARKS.md). The first seven were written by another agent,
Codex, and reviewed on 2026-09-14; each README's own note says what its counts describe. The snapshots of
Codex's waveshaping-transition research are on branch `archive/codex-2026-09-12`. The framework session
wrote the snapshot-publication record.
