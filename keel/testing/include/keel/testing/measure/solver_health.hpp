#pragma once

#include <algorithm>
#include <cstdint>

// Solver-health assertions (KR-04 of the Electrical Abstractions work, 2026-12-10; docs/TESTING.md "Measurement
// kit"). A unit that solves an implicit system per sample - a circuit model by Newton's method, say - keeps these
// statistics over a render and the test judges them against declared limits. The kit fixes only the shape: how a
// unit counts iterations, what it calls a failure and how it scales its residual are the unit's, and its documents
// say so. The scaled residual is the residual the unit's convergence test compares, divided by that test's
// threshold, so 1 is the edge of convergence. Plain data, trivially copyable: a unit can keep one on its audio
// thread and hand a copy to the test.

namespace keel::testing::measure {

struct SolverStats {
    std::uint64_t solves = 0;               ///< systems solved (samples, or substeps)
    std::uint64_t iterations = 0;           ///< Newton iterations over all of them
    std::uint32_t worstIterations = 0;      ///< the most any one solve took
    std::uint64_t failures = 0;             ///< solves that stopped without converging (iteration cap, singular step)
    double worstScaledResidual = 0.0;       ///< the largest final residual over the convergence threshold

    /// Adds one solve.
    constexpr void record(std::uint32_t iterationsTaken, bool converged, double scaledResidual) noexcept {
        solves += 1;
        iterations += iterationsTaken;
        worstIterations = std::max(worstIterations, iterationsTaken);
        failures += converged ? 0u : 1u;
        worstScaledResidual = worse(worstScaledResidual, scaledResidual);
    }

    /// Folds in another render's statistics (another channel, another block).
    constexpr void merge(const SolverStats& other) noexcept {
        solves += other.solves;
        iterations += other.iterations;
        worstIterations = std::max(worstIterations, other.worstIterations);
        failures += other.failures;
        worstScaledResidual = worse(worstScaledResidual, other.worstScaledResidual);
    }

    /// The larger residual; a residual that is not a number is the worst there is, and stays so.
    [[nodiscard]] static constexpr double worse(double held, double next) noexcept {
        if (held != held) { // NaN
            return held;
        }
        return !(next <= held) ? next : held;
    }
};

struct SolverHealthLimits {
    std::uint32_t maxIterations = 8;        ///< no solve may take more
    std::uint64_t maxFailures = 0;          ///< no more solves may fail
    double maxScaledResidual = 1.0;         ///< no final residual may exceed this times the convergence threshold
};

struct SolverHealthReport {
    bool valid = false;                     ///< at least one solve was recorded
    bool iterationsOk = false;
    bool failuresOk = false;
    bool residualOk = false;
    bool pass = false;                      ///< valid and all three
    double meanIterations = 0.0;
};

/// Judges `stats` against `limits`.
[[nodiscard]] constexpr SolverHealthReport solverHealth(const SolverStats& stats, const SolverHealthLimits& limits) noexcept {
    SolverHealthReport report;
    report.valid = stats.solves > 0;
    report.iterationsOk = stats.worstIterations <= limits.maxIterations;
    report.failuresOk = stats.failures <= limits.maxFailures;
    report.residualOk = stats.worstScaledResidual <= limits.maxScaledResidual; // false for NaN
    report.pass = report.valid && report.iterationsOk && report.failuresOk && report.residualOk;
    report.meanIterations =
        stats.solves > 0 ? static_cast<double>(stats.iterations) / static_cast<double>(stats.solves) : 0.0;
    return report;
}

} // namespace keel::testing::measure
