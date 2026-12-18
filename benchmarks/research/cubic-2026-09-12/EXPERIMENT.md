# Shape-preserving cubic ADAA experiment

Predeclared before implementation/measurement, 2026-09-12. Candidate: a C1 cubic
through 2..64 supplied points, constant endpoint tails and zero endpoint slopes.
Interior slopes use the weighted harmonic mean described by
[Fritsch/Butland (1984)](https://epubs.siam.org/doi/abs/10.1137/0905021) and the
[official PCHIP documentation](https://docs.scipy.org/doc/scipy/reference/generated/scipy.interpolate.PchipInterpolator.html).
Zero endpoint slopes deliberately differ from ordinary PCHIP endpoint estimates.
[Werner/Azelborn (DAFx 2023)](https://www.dafx.de/paper-archive/2023/DAFx23_paper_61.pdf)
motivates polynomial waveshaping with ADAA. No implementation code is copied.

Gates declared now:

- <=4 KiB prepared object and <=32 bytes per channel. No processing allocation,
  locks, I/O or transcendental calls; fixed bounded search/integration work.
- Interpolates supplied values, continuous first derivative including tails,
  monotone on each segment, no overshoot (2e-13 rounding tolerance). Cover
  nonuniform spacing, sign reversals, flat sections and minimum-scale spacing.
- Double averages within 2e-13 absolute of an independent Hermite/Simpson
  reference, including narrow intervals near coordinate 64 and adjacent floats.
  Finite extreme inputs and rejected preparations preserve the stated contract.
- Two-point curve (-1,-1),(1,1) matches analytic SoftCubic ADAA within
  2e-13 double / 2e-6 float. This is also a negative-control regression target.
- >=5 dB reduction in non-harmonic alias power against the SAME cubic memoryless
  transfer for two-point saturation and the odd five-point folder, bins
  683/2731/5461, drives 2/4, 32768 coherent samples, 48 kHz. Record the linear
  curve alongside it for context, without a universal cubic-vs-linear gate:
  interpolation changes the transfer and harmonics. Exclude coincident harmonic
  aliases; normalize each output to its own fundamental. Preserve failures.
- Release median <=200 ns/sample on i9-14900HX for declared 2/5/64-point
  float/double 512-sample fixtures, including output consumption. Not a deadline.
- Block replay, independent shared-curve channels, reset/non-finite recovery,
  processor conformance and installed SDK consumption pass. Complete four
  Windows compiler/configuration legs, ASan and repository audits.

Only promote after numerical/integration gates pass and measured cost/quality
support the documented scope. No C2, automated morphing or higher-order ADAA claim.
