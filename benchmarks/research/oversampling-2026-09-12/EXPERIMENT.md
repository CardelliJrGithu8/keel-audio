# Matched-transfer ADAA and oversampling experiment

Predeclared 2026-09-12 before implementing/measuring this experiment. Compare existing
PiecewiseCurve/CubicCurve with Oversampler at 1x/2x/4x, memoryless and first-order ADAA.
Do not change existing DSP arithmetic or introduce a new stable public wrapper merely
to combine them. A bounded installed example can make the composition reviewable.

Primary motivation: [Parker/Zavalishin/Le Bivic, DAFx 2016](https://www.dafx.de/paper-archive/details.php?id=vem_XXF5qBbfiWOH2RVVAA)
describes continuous-time antialiasing combined with low-order oversampling;
[Holters, DAFx 2022](https://www.dafx.de/paper-archive/details/ipdAiRl7vCBKH-p3HY6_IQ)
retains a negative comparison against oversampled ADAA. These are research inputs,
not measured claims about KEEL. No source code or new runtime dependency is imported.

Gates and method:

- Compare hard clipping, two-point cubic saturation, linear and cubic five-point
  folders at coherent bins 683/2731/5461, drives 2/4, 32768 samples and 48 kHz.
  Render one complete periodic warmup before collecting the next period, including
  every filter and ADAA history. Use the same transfer/drive and 63-tap beta-9
  half-band design across methods. Retain 144 rows per compiler/configuration
  (4 curves x 3 bins x 2 drives x 6 modes; row-count arithmetic corrected before measurement).
- Record non-harmonic alias power relative to each output's own fundamental,
  excluding DC and coincident odd harmonics. Also record fundamental amplitude and
  output peak, so attenuation is visible. This is not total error or an audible ranking.
- Hypothesis: 4x ADAA improves alias power by >=12 dB against 1x memoryless on every
  declared fixture. Record 2x/4x memoryless-vs-ADAA comparisons without assuming the
  combined path always wins. Preserve any failing hypothesis without relaxing it.
- Linear-response fixtures at five coherent frequencies up to ~20 kHz must match
  the expected ADAA/oversampling-only ratio exp(-j*w/(2*factor))*cos(w/(2*factor))
  within 2e-4 complex magnitude. Report measured absolute gain and nominal delays
  0/0.5, 31/31.25, 47/47.125 outer samples for memoryless/ADAA. Fractional delay
  is not rounded into a host compensation claim.
- Composition matches an independent zero-stuff/full-FIR/time-domain polynomial
  reference within 2e-5 float. Exact block replay, independent stereo histories,
  reset, zero calls, invalid configuration/input rejection and RT guard checks pass.
  A deliberately broken filter/ADAA composition must fail the independent reference.
- Example is bounded to 1..2 channels, 1..4096 outer frames per call, factor 1/2/4
  and drive 0..64. Oversampled source magnitude <=64 prevents FIR overflow; reject
  invalid source before advancing that channel. No allocation/locks/I/O/libm in
  processing. Curve must remain immutable/alive; factor/mode changes require stopped
  preparation. Existing default CLI renders retain exact 1x ADAA behavior.
- <=1000 ns per outer sample Release median for 512-frame mono 1x/2x/4x modes
  with the five-point cubic folder, drive 4, on i9-14900HX. Include input validation
  and output consumption, exclude preparation/I/O. This is not a callback deadline.
- All four Windows test legs, ASan, ODR/layering/docs/SBOM/install audits and external
  SDK renders pass. No native Mac, real-DAW, graph fractional-latency or dry/wet
  compensation acceptance follows from this experiment.

Promote measured composition guidance and installed example modes if correctness,
cost and declared quality support them. A general public class, dynamic mode changes,
feedback compensation or different filter design requires separate evidence.
