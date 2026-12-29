// The validation instruments of the measurement kit (KR-04 of the Electrical Abstractions work, 2026-12-10;
// docs/TESTING.md "Measurement kit"): stepped sine, reference comparison, recovery after overload and solver
// health, each against values known by construction and each with a fault it must catch.

#include <keel/testing/measure/recovery.hpp>
#include <keel/testing/measure/reference_compare.hpp>
#include <keel/testing/measure/solver_health.hpp>
#include <keel/testing/measure/stepped_sine.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>
#include <vector>

using namespace keel::testing::measure;

namespace {

constexpr double kRate = 48000.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

/// A digital one-pole lowpass, y[n] = y[n-1] + a (x[n] - y[n-1]), from rest.
std::vector<double> onePole(std::span<const double> x, double a, double gain = 1.0) {
    std::vector<double> y(x.size());
    double state = 0.0;
    for (std::size_t n = 0; n < x.size(); ++n) {
        state += a * (x[n] - state);
        y[n] = gain * state;
    }
    return y;
}

/// Its transfer function: a / (1 - (1 - a) e^(-i w)).
std::complex<double> onePoleResponse(double hz, double a) {
    const std::complex<double> zInverse = std::polar(1.0, -kTwoPi * hz / kRate);
    return a / (1.0 - (1.0 - a) * zInverse);
}

} // namespace

KEEL_TEST(testing_measure_stepped_sine_reads_a_known_filter_and_catches_a_wrong_model) {
    const double a = 1.0 - std::exp(-kTwoPi * 1000.0 / kRate);
    const UnitRenderer unit = [a](std::span<const double> x) { return onePole(x, a); };
    SteppedSineSettings settings;
    settings.sampleRate = kRate;
    const SteppedSineReport exact = steppedSine(unit, [a](double hz) { return onePoleResponse(hz, a); }, settings);
    KEEL_REQUIRE(exact.valid);
    KEEL_CHECK(exact.pass);
    KEEL_CHECK(std::fabs(exact.worstErrorDb) < 1e-9 && std::fabs(exact.worstErrorDegrees) < 1e-7);
    KEEL_CHECK_EQ(exact.bandLowHz, 20.0);
    KEEL_CHECK_EQ(exact.bandHighHz, 19200.0); // 0.4 fs is below 20 kHz at 48 kHz
    KEEL_CHECK(exact.points.size() >= 25 && exact.points.front().hz == 20.0 && exact.points.back().hz == 19200.0);
    KEEL_CHECK_EQ(exact.judgedPoints, exact.points.size());
    std::printf("    one-pole against its own transfer function: %zu points, worst %.2e dB, %.2e degrees\n",
                exact.points.size(), exact.worstErrorDb, exact.worstErrorDegrees);

    // The fault: the analogue RC prototype is not what the digital one-pole does near Nyquist.
    const SteppedSineReport analogue = steppedSine(
        unit, [](double hz) { return 1.0 / std::complex<double>(1.0, hz / 1000.0); }, settings);
    KEEL_CHECK(analogue.valid && !analogue.pass);
    KEEL_CHECK(std::fabs(analogue.worstErrorDb) > 1.0);
    std::printf("    the same against the analogue RC: worst %.2f dB at %.0f Hz, %.2f degrees at %.0f Hz\n",
                analogue.worstErrorDb, analogue.worstErrorDbHz, analogue.worstErrorDegrees, analogue.worstErrorDegreesHz);

    // A gain error of 1.001 (+0.00869 dB) passes a 0.01 dB tolerance and fails 0.005 dB.
    const UnitRenderer loud = [a](std::span<const double> x) { return onePole(x, a, 1.001); };
    const auto expected = [a](double hz) { return onePoleResponse(hz, a); };
    SteppedSineReport gain = steppedSine(loud, expected, settings);
    KEEL_CHECK(gain.pass);
    KEEL_CHECK(std::fabs(gain.worstErrorDb - 20.0 * std::log10(1.001)) < 1e-9);
    settings.toleranceDb = 0.005;
    gain = steppedSine(loud, expected, settings);
    KEEL_CHECK(gain.valid && !gain.pass);

    // At 32 kHz the band stops at 0.4 fs.
    settings.sampleRate = 32000.0;
    settings.toleranceDb = 0.01;
    const SteppedSineReport low = steppedSine(unit, [](double) { return std::complex<double>(1.0, 0.0); }, settings);
    KEEL_CHECK_EQ(low.bandHighHz, 12800.0);
    KEEL_CHECK(!low.points.empty() && low.points.back().hz <= 12800.0);
}

KEEL_TEST(testing_measure_stepped_sine_removes_only_the_declared_delay) {
    constexpr std::size_t kDelay = 7;
    const UnitRenderer delayed = [](std::span<const double> x) {
        std::vector<double> y(x.size(), 0.0);
        for (std::size_t n = kDelay; n < x.size(); ++n) {
            y[n] = x[n - kDelay];
        }
        return y;
    };
    const auto flat = [](double) { return std::complex<double>(1.0, 0.0); };
    SteppedSineSettings settings;
    settings.delayFrames = kDelay;
    const SteppedSineReport declared = steppedSine(delayed, flat, settings);
    KEEL_CHECK(declared.pass);
    KEEL_CHECK(std::fabs(declared.worstErrorDegrees) < 1e-7);

    settings.delayFrames = 0.0;
    const SteppedSineReport undeclared = steppedSine(delayed, flat, settings);
    KEEL_CHECK(undeclared.valid && !undeclared.pass);
    bool everyPointIsTheDelay = true;
    for (const SteppedSinePoint& p : undeclared.points) {
        const double want = wrapDegrees(-360.0 * p.hz * kDelay / settings.sampleRate);
        everyPointIsTheDelay = everyPointIsTheDelay && std::fabs(wrapDegrees(p.errorDegrees - want)) < 1e-6;
    }
    KEEL_CHECK(everyPointIsTheDelay);

    KEEL_CHECK_EQ(wrapDegrees(358.0), -2.0);
    KEEL_CHECK_EQ(wrapDegrees(-180.0), 180.0);
    KEEL_CHECK_EQ(wrapDegrees(540.0), 180.0);

    // Nothing judged is no pass; a renderer that returns the wrong length is invalid.
    SteppedSineSettings quiet;
    const SteppedSineReport none = steppedSine(
        [](std::span<const double> x) { return std::vector<double>(x.begin(), x.end()); },
        [](double) { return std::complex<double>(1e-6, 0.0); }, quiet);
    KEEL_CHECK(none.valid && none.judgedPoints == 0 && !none.pass);
    const SteppedSineReport broken = steppedSine(
        [](std::span<const double> x) { return std::vector<double>(x.size() - 1, 0.0); }, flat, quiet);
    KEEL_CHECK(!broken.valid && !broken.pass);
    const SteppedSineReport silent = steppedSine(
        [](std::span<const double> x) { return std::vector<double>(x.size(), 0.0); }, flat, quiet);
    KEEL_CHECK(silent.valid && !silent.pass); // -inf dB is not within any tolerance
    const SteppedSineReport undefined = steppedSine(
        [](std::span<const double> x) { return std::vector<double>(x.begin(), x.end()); },
        [](double hz) { return std::complex<double>(hz > 1000.0 ? std::numeric_limits<double>::quiet_NaN() : 1.0, 0.0); },
        quiet);
    KEEL_CHECK(undefined.valid && !undefined.pass); // an expectation that is not a number fails, never passes
}

namespace {

/// The continuous signal the references sample: a 1 kHz fundamental at 0.5, a 30 kHz tone at 0.3 that only a
/// higher rate can hold, and `solverError` at 3 kHz standing for a reference's own discretisation error.
std::vector<double> referenceAt(double rate, std::size_t frames, double solverError) {
    std::vector<double> x(frames);
    for (std::size_t n = 0; n < frames; ++n) {
        const double t = static_cast<double>(n) / rate;
        x[n] = 0.5 * std::sin(kTwoPi * 1000.0 * t) + 0.3 * std::sin(kTwoPi * 30000.0 * t) +
               solverError * std::sin(kTwoPi * 3000.0 * t);
    }
    return x;
}

/// The unit: the fundamental, an error of `error` at 6 kHz (whose peaks land on samples), delayed by `delay`.
std::vector<double> unitAt(std::size_t frames, double error, std::size_t delay) {
    std::vector<double> x(frames, 0.0);
    for (std::size_t n = delay; n < frames; ++n) {
        const double t = static_cast<double>(n - delay) / kRate;
        x[n] = 0.5 * std::sin(kTwoPi * 1000.0 * t) + error * std::sin(kTwoPi * 6000.0 * t);
    }
    return x;
}

} // namespace

KEEL_TEST(testing_measure_reference_compare_reads_a_known_error_and_marks_an_unconverged_reference) {
    constexpr std::size_t kFactor = 16;
    constexpr std::size_t kFrames = 8000;
    const std::vector<double> reference = referenceAt(kRate * kFactor, kFrames * kFactor, 0.0);
    const std::vector<double> refined = referenceAt(kRate * 2 * kFactor, kFrames * 2 * kFactor, 0.0);
    const std::vector<double> unit = unitAt(kFrames, 5e-4, 0);
    ReferenceCompareSettings settings;
    settings.sampleRate = kRate;
    settings.referenceFactor = kFactor;
    settings.fundamentalHz = 1000.0;
    settings.begin = 2000;
    settings.length = 4800; // 600 periods of the 6 kHz error
    settings.worstTolerance = 2e-3;
    settings.rmsTolerance = 1e-3;

    // The lowpass itself: flat to the cutoff, down by its declared stopband beyond the transition.
    const std::vector<double> taps = declaredLowpassTaps(settings.lowpass, kRate * kFactor);
    const auto response = [&](double hz) {
        double sum = 0.0;
        for (std::size_t i = 0; i < taps.size(); ++i) {
            sum += taps[i] * std::cos(kTwoPi * hz * (static_cast<double>(i) - static_cast<double>(taps.size() / 2)) /
                                      (kRate * kFactor));
        }
        return sum;
    };
    double worstStop = 0.0;
    for (double hz = 22000.0; hz <= 0.5 * kRate * kFactor; hz += 137.0) {
        worstStop = std::fmax(worstStop, std::fabs(response(hz)));
    }
    KEEL_CHECK(std::fabs(response(20000.0) - 1.0) < 1e-5 && std::fabs(response(1000.0) - 1.0) < 1e-5);
    KEEL_CHECK(20.0 * std::log10(worstStop) < -110.0);
    std::printf("    declared lowpass at %.0f kHz: %zu taps, gain at the cutoff %+.2e, worst stopband %.1f dB\n",
                kRate * kFactor / 1000.0, taps.size(), response(20000.0) - 1.0, 20.0 * std::log10(worstStop));

    const ReferenceCompareReport good = compareToReference(unit, reference, refined, settings);
    KEEL_REQUIRE(good.valid);
    KEEL_CHECK(good.refinementChecked && !good.inconclusive && good.withinTolerance && good.pass);
    KEEL_CHECK(std::fabs(good.fundamentalAmplitude - 0.5) < 1e-5);
    KEEL_CHECK(std::fabs(good.worstError / 1e-3 - 1.0) < 1e-3);                  // 5e-4 over 0.5
    KEEL_CHECK(std::fabs(good.rmsError / (1e-3 / std::sqrt(2.0)) - 1.0) < 1e-3); // a sine's RMS
    KEEL_CHECK(good.refinementWorstChange < 1e-5);
    std::printf("    a 1e-3 error: worst %.6e, RMS %.6e, fundamental %.7f; the refined reference moved %.2e\n",
                good.worstError, good.rmsError, good.fundamentalAmplitude, good.refinementWorstChange);

    // Faults. A lowpass too weak to remove the 30 kHz tone lets it alias into the comparison.
    ReferenceCompareSettings weak = settings;
    weak.lowpass.stopbandDb = 40.0;
    const ReferenceCompareReport leaked = compareToReference(unit, reference, refined, weak);
    KEEL_CHECK(leaked.valid && !leaked.pass && leaked.worstError > 3e-3);
    // An undeclared latency of 3 frames.
    const ReferenceCompareReport late = compareToReference(unitAt(kFrames, 5e-4, 3), reference, refined, settings);
    KEEL_CHECK(late.valid && !late.withinTolerance && !late.pass);
    settings.unitDelayFrames = 3;
    KEEL_CHECK(compareToReference(unitAt(kFrames, 5e-4, 3), reference, refined, settings).pass);
    settings.unitDelayFrames = 0;
    // A reference whose own error halves with its step: 5e-4 at R, 2.5e-4 at 2R moves it by 5e-4 of the
    // fundamental, more than a tenth of the 2e-3 tolerance: inconclusive, though the unit is within tolerance.
    const ReferenceCompareReport moving = compareToReference(unit, referenceAt(kRate * kFactor, kFrames * kFactor, 5e-4),
                                                             referenceAt(kRate * 2 * kFactor, kFrames * 2 * kFactor, 2.5e-4),
                                                             settings);
    KEEL_CHECK(moving.valid && moving.refinementChecked && moving.inconclusive && !moving.pass);
    KEEL_CHECK(std::fabs(moving.refinementWorstChange / 5e-4 - 1.0) < 1e-2);
    // Each criterion on its own: a loose RMS tolerance leaves the worst change to decide, and the other way about.
    {
        const std::vector<double> coarse = referenceAt(kRate * kFactor, kFrames * kFactor, 5e-4);
        const std::vector<double> fine = referenceAt(kRate * 2 * kFactor, kFrames * 2 * kFactor, 2.5e-4);
        ReferenceCompareSettings byWorst = settings;
        byWorst.rmsTolerance = 1e-2;
        ReferenceCompareSettings byRms = settings;
        byRms.worstTolerance = 1e-2;
        KEEL_CHECK(compareToReference(unit, coarse, fine, byWorst).inconclusive);
        KEEL_CHECK(compareToReference(unit, coarse, fine, byRms).inconclusive);
        byWorst.worstTolerance = 1e-2; // both loose: the same reference is now converged enough
        KEEL_CHECK(!compareToReference(unit, coarse, fine, byWorst).inconclusive);
    }
    std::printf("    an unconverged reference moved %.3e (a tenth of the tolerance is %.1e): inconclusive\n",
                moving.refinementWorstChange, 0.1 * settings.worstTolerance);
    // No refined reference: inconclusive. A region the buffers do not cover: invalid.
    const ReferenceCompareReport alone = compareToReference(unit, reference, {}, settings);
    KEEL_CHECK(alone.valid && !alone.refinementChecked && alone.inconclusive && alone.withinTolerance && !alone.pass);
    ReferenceCompareSettings outside = settings;
    outside.begin = kFrames - 100;
    KEEL_CHECK(!compareToReference(unit, reference, refined, outside).valid);
    // A larger error fails its tolerance.
    KEEL_CHECK(!compareToReference(unitAt(kFrames, 2e-3, 0), reference, refined, settings).withinTolerance);
}

KEEL_TEST(testing_measure_recovery_time_reads_a_known_decay_and_waits_for_the_last_excursion) {
    constexpr std::size_t kFrames = 24000;
    constexpr std::size_t kEnd = 4800;
    constexpr double kTau = 480.0;
    std::vector<double> linear(kFrames);
    std::vector<double> overloaded(kFrames);
    for (std::size_t n = 0; n < kFrames; ++n) {
        linear[n] = 0.5 * std::sin(kTwoPi * 440.0 * static_cast<double>(n) / kRate);
        overloaded[n] = n < kEnd ? 1.0 : linear[n] + 0.5 * std::exp(-static_cast<double>(n - kEnd) / kTau);
    }
    RecoverySettings settings;
    settings.sampleRate = kRate;
    settings.overloadEndFrame = kEnd;
    settings.toleranceSeconds = 0.05;
    const RecoveryReport report = recoveryTime(overloaded, linear, settings);
    KEEL_REQUIRE(report.valid);
    // 0.5 e^(-k / tau) <= 0.01 x peak first at k = ceil(tau ln(0.5 / band)).
    const auto expected = static_cast<std::size_t>(std::ceil(kTau * std::log(0.5 / report.bandAbsolute)));
    KEEL_CHECK(report.recovered && report.pass);
    KEEL_CHECK_EQ(report.recoveryFrames, expected);
    KEEL_CHECK(std::fabs(report.deviationAtEnd - 0.5 / report.linearPeak) < 1e-12);
    KEEL_CHECK(report.worstAfterRecovery <= settings.band);
    std::printf("    a 10 ms decay into a 1%% band: %zu frames (%.2f ms), expected %zu\n", report.recoveryFrames,
                report.recoverySeconds * 1000.0, expected);
    settings.toleranceSeconds = 0.04;
    KEEL_CHECK(!recoveryTime(overloaded, linear, settings).pass);
    settings.toleranceSeconds = 0.05;

    // Faults. Back in band, then out again: recovery is after the last excursion.
    std::vector<double> relapse = overloaded;
    relapse[kEnd + 10000] += 0.1;
    const RecoveryReport late = recoveryTime(relapse, linear, settings);
    KEEL_CHECK(late.recovered && late.recoveryFrames == 10001 && !late.pass);
    // A deviation that never decays below the band.
    std::vector<double> stuck = linear;
    for (std::size_t n = kEnd; n < kFrames; ++n) {
        stuck[n] += 0.02;
    }
    const RecoveryReport never = recoveryTime(stuck, linear, settings);
    KEEL_CHECK(never.valid && !never.recovered && !never.pass);
    // A render that ends too soon after coming back shows nothing.
    const std::size_t shortLength = kEnd + expected + 100;
    const RecoveryReport brief = recoveryTime(std::span<const double>(overloaded).first(shortLength),
                                              std::span<const double>(linear).first(shortLength), settings);
    KEEL_CHECK(brief.valid && !brief.recovered && !brief.pass);
    // A non-finite sample is out of band.
    std::vector<double> poisoned = overloaded;
    poisoned[kFrames - 1] = std::numeric_limits<double>::quiet_NaN();
    KEEL_CHECK(!recoveryTime(poisoned, linear, settings).recovered);
    // Mismatched renders are invalid.
    KEEL_CHECK(!recoveryTime(std::span<const double>(overloaded).first(100), linear, settings).valid);
}

KEEL_TEST(testing_measure_solver_health_judges_each_limit_on_its_own) {
    SolverStats stats;
    for (std::uint32_t i = 0; i < 1000; ++i) {
        stats.record(2 + i % 3, true, 0.01 * (i % 7));
    }
    SolverHealthLimits limits;
    limits.maxIterations = 4;
    limits.maxScaledResidual = 0.1;
    SolverHealthReport report = solverHealth(stats, limits);
    KEEL_CHECK(report.valid && report.pass);
    KEEL_CHECK_EQ(stats.worstIterations, 4u);
    KEEL_CHECK(std::fabs(report.meanIterations - 2.999) < 1e-12); // 334 x 2, 333 x 3, 333 x 4
    KEEL_CHECK(std::fabs(stats.worstScaledResidual - 0.06) < 1e-15);

    SolverStats slow = stats;
    slow.record(5, true, 0.0);
    report = solverHealth(slow, limits);
    KEEL_CHECK(!report.pass && !report.iterationsOk && report.failuresOk && report.residualOk);
    SolverStats failed = stats;
    failed.record(4, false, 0.0);
    report = solverHealth(failed, limits);
    KEEL_CHECK(!report.pass && report.iterationsOk && !report.failuresOk && report.residualOk);
    SolverStats loose = stats;
    loose.record(2, true, 0.2);
    report = solverHealth(loose, limits);
    KEEL_CHECK(!report.pass && report.iterationsOk && report.failuresOk && !report.residualOk);
    // A residual that is not a number stays the worst, whatever comes after it, and through a merge.
    SolverStats poisoned = stats;
    poisoned.record(2, true, std::numeric_limits<double>::quiet_NaN());
    poisoned.record(2, true, 0.0);
    SolverStats merged;
    merged.merge(stats);
    merged.merge(poisoned);
    KEEL_CHECK(!solverHealth(poisoned, limits).residualOk && !solverHealth(merged, limits).residualOk);
    KEEL_CHECK_EQ(merged.solves, 2 * stats.solves + 2);
    // Nothing recorded is no pass.
    KEEL_CHECK(!solverHealth(SolverStats{}, limits).pass);
}
