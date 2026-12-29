#pragma once

#include <keel/dsp/piecewise_curve.hpp>

namespace keel::dsp {

/// C1 shape-preserving cubic through supplied points, with constant endpoint tails.
/// Weighted harmonic interior slopes; zero endpoint slopes join the tails smoothly.
/// Each segment stays within its endpoint values. Second derivatives may jump.
/// Prepare on Control with ALL borrowers stopped; share immutable reads only, keeping
/// this stable address alive until all borrowers stop. Fixed storage, no heap allocation.
/// See docs/CUBIC_WAVESHAPING.md and ADR-0037. This changes the linear curve's timbre.
class CubicCurve {
public:
    static constexpr uint32_t kMaxPoints = PiecewiseCurve::kMaxPoints;
    static constexpr double kMaxInput = PiecewiseCurve::kMaxInput;
    static constexpr double kMaxOutput = PiecewiseCurve::kMaxOutput;
    static constexpr double kMinSpacing = PiecewiseCurve::kMinSpacing;

    CubicCurve() noexcept = default;
    CubicCurve(const CubicCurve&) = delete;
    CubicCurve& operator=(const CubicCurve&) = delete;

    /// Same finite point/spacing limits as PiecewiseCurve. Failure preserves the old curve.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, std::span<const CurvePoint>) noexcept;
    [[nodiscard]] bool valid() const noexcept { return count_ >= 2; }
    [[nodiscard]] uint32_t pointCount() const noexcept { return count_; }
    /// Memoryless transfer and its first derivative; unprepared/non-finite input returns zero.
    [[nodiscard]] double value(double input) const noexcept KEEL_RT;
    [[nodiscard]] double derivative(double input) const noexcept KEEL_RT;
    /// Exact cubic interval average up to rounding, including the equal-input limit. Bounded
    /// local integration avoids global-antiderivative subtraction and epsilon switches.
    /// Invalid/unprepared returns zero. Constant tails accept all finite double inputs.
    [[nodiscard]] double average(double a, double b) const noexcept KEEL_RT;

private:
    [[nodiscard]] int32_t segment(double x) const noexcept;
    [[nodiscard]] double position(uint32_t i, double x) const noexcept;
    [[nodiscard]] double bezier(uint32_t i, double t) const noexcept;
    [[nodiscard]] double partial(int32_t i, double a, double b) const noexcept;
    [[nodiscard]] double area(uint32_t first, uint32_t end) const noexcept;
    std::array<CurvePoint, kMaxPoints> points_{};
    std::array<double, kMaxPoints> inverseWidths_{};
    std::array<std::array<double, 2>, kMaxPoints> controls_{};
    std::array<double, kMaxPoints * 2> areas_{};
    double minimum_ = 0, maximum_ = 0;
    uint32_t count_ = 0;
};

} // namespace keel::dsp
