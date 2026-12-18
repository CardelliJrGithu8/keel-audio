#pragma once

#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>

#include <array>
#include <span>

namespace keel::dsp {

struct CurvePoint {
    double input = 0;
    double output = 0;
};

/// Prepared continuous piecewise-linear transfer with constant endpoint extensions.
/// Prepare on Control with ALL borrowers stopped. Share immutable reads across channels;
/// keep the curve alive at its stable address until every borrower is stopped/unbound.
/// Fixed storage, no heap allocation. See docs/PIECEWISE_WAVESHAPING.md and ADR-0036.
class PiecewiseCurve {
public:
    static constexpr uint32_t kMaxPoints = 64;
    static constexpr double kMaxInput = 64;
    static constexpr double kMaxOutput = 16;
    static constexpr double kMinSpacing = 1e-9;

    PiecewiseCurve() noexcept = default;
    PiecewiseCurve(const PiecewiseCurve&) = delete;
    PiecewiseCurve& operator=(const PiecewiseCurve&) = delete;

    /// 2..64 finite points, increasing inputs in [-64,64], spacing >=1e-9, outputs in [-16,16].
    /// Copies points and prepares a tree of segment areas. Failure preserves the old curve.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, std::span<const CurvePoint>) noexcept;
    [[nodiscard]] bool valid() const noexcept { return count_ >= 2; }
    [[nodiscard]] uint32_t pointCount() const noexcept { return count_; }

    /// Stateless memoryless transfer. Unprepared or non-finite input returns zero.
    [[nodiscard]] double value(double input) const noexcept KEEL_RT;
    /// Average over the straight segment joining a and b, including the a==b limit.
    /// No global-antiderivative subtraction or epsilon switch. Invalid/unprepared returns zero.
    [[nodiscard]] double average(double a, double b) const noexcept KEEL_RT;

private:
    [[nodiscard]] int32_t segment(double x) const noexcept;
    [[nodiscard]] double inSegment(int32_t segment, double x) const noexcept;
    [[nodiscard]] double area(uint32_t first, uint32_t end) const noexcept;
    std::array<CurvePoint, kMaxPoints> points_{};
    std::array<double, kMaxPoints> inverseWidths_{};
    std::array<double, kMaxPoints * 2> areas_{};
    double minimum_ = 0, maximum_ = 0;
    uint32_t count_ = 0;
};

} // namespace keel::dsp
