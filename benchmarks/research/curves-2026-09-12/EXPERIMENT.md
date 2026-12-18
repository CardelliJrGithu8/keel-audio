# Prepared piecewise-curve ADAA experiment

Predeclared before measuring the candidate, 2026-09-12. Scope: continuous piecewise-linear
curves with constant endpoint extensions, 2..64 points, fixed preparation storage. No rounded
corners, jump discontinuities, automated curve morphing or second-order ADAA in this slice.

Primary research: [Werner/Azelborn, DAFx 2023](https://www.dafx.de/paper-archive/2023/DAFx23_paper_61.pdf)
describes ADAA for piecewise polynomials; [Gabrielli/Squartini, DAFx 2025](https://www.dafx.de/paper-archive/2025/DAFx25_paper_30.pdf)
examines numerically integrated lookup tables. The selected candidate integrates the declared
linear curve exactly up to floating-point error. A general sampled-antiderivative approximation
and smooth polynomial corners remain separate experiments. No implementation code is copied.

Gates:

- <=3 KiB curve object, <=32 bytes per channel, no processing allocation or transcendental calls.
- Double interval averages match an independent piece-by-piece integral within 2e-13 absolute;
  midpoint quadrature within 1e-6 on the declared asymmetric/folding fixtures. Near-equal inputs
  and joins remain finite/continuous, including adjacent representable values and finite extremes.
- A two-point hard-clip curve matches the specialized analytic clipper to 2e-13 double / 2e-6 float.
- At least 6 dB less non-harmonic alias power than the same memoryless transfer, normalized to
  each output's fundamental, for hard clipping and a specified odd five-point wavefolder at
  coherent bins 683/2731/5461, drives 2/4, 32768 samples and 48 kHz. Coincident harmonic aliases
  are excluded; the metric is not total waveform error. Record any rejected hypothesis.
- Explicitly verify the linear moving-average response and block replay, reset, non-finite
  recovery, curve sharing, failed preparation and processor integration.
- Release median <=150 ns/sample on the i9-14900HX for declared 2/5/64-point float/double
  512-sample fixtures, including output consumption. This is an adoption budget for those
  fixtures, not a deadline or whole-framework performance claim.
- Pass all four Windows compiler/configuration legs, ASan, audits and an installed SDK consumer.

Promote the candidate only after numerical/integration gates pass and measured quality/cost
support its documented scope. Keep this original experiment and any failed results unchanged.
