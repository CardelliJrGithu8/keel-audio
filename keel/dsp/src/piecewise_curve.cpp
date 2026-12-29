#include <keel/dsp/piecewise_curve.hpp>

#include <algorithm>
#include <limits>

namespace keel::dsp {
namespace {
bool finite(double x) noexcept {
    constexpr double bound = std::numeric_limits<double>::max();
    return x >= -bound && x <= bound;
}
} // namespace

base::Status PiecewiseCurve::prepare(const base::NonRealtime&, std::span<const CurvePoint> points) noexcept {
    if (points.size() < 2 || points.size() > kMaxPoints) {
        return base::baseError(base::BaseError::InvalidArgument, "curve requires 2..64 points");
    }
    for (uint32_t i = 0; i < points.size(); ++i) {
        const auto& p = points[i];
        if (!(p.input >= -kMaxInput && p.input <= kMaxInput && p.output >= -kMaxOutput &&
              p.output <= kMaxOutput) ||
            (i != 0 && p.input - points[i - 1].input < kMinSpacing)) {
            return base::baseError(base::BaseError::InvalidArgument, "invalid curve point or spacing");
        }
    }
    // All rejection precedes writes. No allocation or fallible work remains.
    count_ = static_cast<uint32_t>(points.size());
    minimum_ = maximum_ = points[0].output;
    for (uint32_t i = 0; i < count_; ++i) {
        points_[i] = points[i];
        minimum_ = std::min(minimum_, points[i].output);
        maximum_ = std::max(maximum_, points[i].output);
    }
    areas_.fill(0);
    for (uint32_t i = 0; i + 1 < count_; ++i) {
        const double width = points_[i + 1].input - points_[i].input;
        inverseWidths_[i] = 1 / width;
        areas_[kMaxPoints + i] = width * ((points_[i].output + points_[i + 1].output) * .5);
    }
    for (uint32_t i = kMaxPoints - 1; i != 0; --i) {
        areas_[i] = areas_[i * 2] + areas_[i * 2 + 1];
    }
    return {};
}

int32_t PiecewiseCurve::segment(double x) const noexcept {
    if (x < points_[0].input) {
        return -1;
    }
    if (x >= points_[count_ - 1].input) {
        return static_cast<int32_t>(count_ - 1);
    }
    uint32_t low = 0, high = count_ - 1;
    while (high - low > 1) {
        const uint32_t middle = low + (high - low) / 2;
        if (x < points_[middle].input) {
            high = middle;
        } else {
            low = middle;
        }
    }
    return static_cast<int32_t>(low);
}

double PiecewiseCurve::inSegment(int32_t index, double x) const noexcept {
    if (index < 0) {
        return points_[0].output;
    }
    const auto i = static_cast<uint32_t>(index);
    if (i >= count_ - 1) {
        return points_[count_ - 1].output;
    }
    const double t = std::clamp((x - points_[i].input) * inverseWidths_[i], 0.0, 1.0);
    return (1 - t) * points_[i].output + t * points_[i + 1].output;
}

double PiecewiseCurve::area(uint32_t first, uint32_t end) const noexcept {
    // Disjoint tree nodes wholly inside the requested interval: no subtraction of two large
    // prefixes to recover a tiny local area. At most seven levels, independent of input jumps.
    uint32_t left = kMaxPoints + first, right = kMaxPoints + end;
    double sum = 0;
    for (uint32_t level = 0; level < 7 && left < right; ++level) {
        if ((left & 1u) != 0) {
            sum += areas_[left++];
        }
        if ((right & 1u) != 0) {
            sum += areas_[--right];
        }
        left /= 2;
        right /= 2;
    }
    return sum;
}

double PiecewiseCurve::value(double input) const noexcept KEEL_RT {
    return valid() && finite(input) ? inSegment(segment(input), input) : 0;
}

double PiecewiseCurve::average(double a, double b) const noexcept KEEL_RT {
    if (!valid() || !finite(a) || !finite(b)) {
        return 0;
    }
    const double low = std::min(a, b), high = std::max(a, b);
    const int32_t first = segment(low), last = segment(high);
    if (first == last) {
        return .5 * (inSegment(first, low) + inSegment(last, high));
    }
    // Halve only when full distances might overflow. Tiny near-join intervals retain their
    // full precision; DAZ/FTZ collapse, if enabled by the caller, uses the continuous limit.
    constexpr double halfMax = std::numeric_limits<double>::max() * .5;
    const double scale = low < -halfMax || high > halfMax ? .5 : 1;
    const double distance = high * scale - low * scale;
    if (distance == 0) {
        return value(low * .5 + high * .5);
    }
    const auto leftKnot = static_cast<uint32_t>(first + 1);
    const auto rightKnot = static_cast<uint32_t>(last);
    const double leftAverage = .5 * (inSegment(first, low) + points_[leftKnot].output);
    const double rightAverage = .5 * (points_[rightKnot].output + inSegment(last, high));
    const double leftWeight = (points_[leftKnot].input * scale - low * scale) / distance;
    const double rightWeight = (high * scale - points_[rightKnot].input * scale) / distance;
    const double result =
        leftAverage * leftWeight + rightAverage * rightWeight + area(leftKnot, rightKnot) * scale / distance;
    return std::clamp(result, minimum_, maximum_);
}

} // namespace keel::dsp
