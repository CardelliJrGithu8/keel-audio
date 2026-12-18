#include <keel/dsp/cubic_curve.hpp>

#include <algorithm>
#include <limits>

namespace keel::dsp {
namespace {
bool finite(double x) noexcept {
    constexpr double bound = std::numeric_limits<double>::max();
    return x >= -bound && x <= bound;
}
double mix(double a, double b, double t) noexcept {
    return (1 - t) * a + t * b;
}
} // namespace

base::Status CubicCurve::prepare(const base::NonRealtime&, std::span<const CurvePoint> points) noexcept {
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
    // Validation precedes every write. Secants are bounded by the input/spacing limits.
    count_ = static_cast<uint32_t>(points.size());
    minimum_ = maximum_ = points[0].output;
    std::array<double, kMaxPoints> widths{}, secants{}, slopes{};
    for (uint32_t i = 0; i < count_; ++i) {
        points_[i] = points[i];
        minimum_ = std::min(minimum_, points[i].output);
        maximum_ = std::max(maximum_, points[i].output);
        if (i + 1 < count_) {
            widths[i] = points[i + 1].input - points[i].input;
            inverseWidths_[i] = 1 / widths[i];
            secants[i] = (points[i + 1].output - points[i].output) / widths[i];
        }
    }
    for (uint32_t i = 1; i + 1 < count_; ++i) {
        const double left = secants[i - 1], right = secants[i];
        if ((left > 0 && right > 0) || (left < 0 && right < 0)) {
            const double a = left > 0 ? left : -left, b = right > 0 ? right : -right;
            const double small = std::min(a, b);
            const double weight = (2 * widths[i] + widths[i - 1]) / (3 * (widths[i] + widths[i - 1]));
            // Scaled harmonic mean avoids reciprocals of tiny secants and overflow.
            const double magnitude = small / (weight * (small / a) + (1 - weight) * (small / b));
            slopes[i] = left > 0 ? magnitude : -magnitude;
        }
    }
    areas_.fill(0);
    for (uint32_t i = 0; i + 1 < count_; ++i) {
        const double a = points_[i].output, b = points_[i + 1].output;
        // Harmonic slopes keep both control ordinates in the endpoint convex hull.
        // Clamp only to contain final floating-point rounding at the bound.
        controls_[i][0] = std::clamp(a + widths[i] * (slopes[i] / 3), std::min(a, b), std::max(a, b));
        controls_[i][1] = std::clamp(b - widths[i] * (slopes[i + 1] / 3), std::min(a, b), std::max(a, b));
        areas_[kMaxPoints + i] = widths[i] * (.25 * (a + b + controls_[i][0] + controls_[i][1]));
    }
    for (uint32_t i = kMaxPoints - 1; i != 0; --i) {
        areas_[i] = areas_[i * 2] + areas_[i * 2 + 1];
    }
    return {};
}

int32_t CubicCurve::segment(double x) const noexcept {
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

double CubicCurve::position(uint32_t i, double x) const noexcept {
    return std::clamp((x - points_[i].input) * inverseWidths_[i], 0.0, 1.0);
}

double CubicCurve::bezier(uint32_t i, double t) const noexcept {
    const double a = mix(points_[i].output, controls_[i][0], t);
    const double b = mix(controls_[i][0], controls_[i][1], t);
    const double c = mix(controls_[i][1], points_[i + 1].output, t);
    return mix(mix(a, b, t), mix(b, c, t), t);
}

double CubicCurve::partial(int32_t index, double a, double b) const noexcept {
    if (index < 0) {
        return points_[0].output;
    }
    const auto i = static_cast<uint32_t>(index);
    if (i >= count_ - 1) {
        return points_[count_ - 1].output;
    }
    // Two-point Gauss-Legendre is exact for a cubic. Work in local normalized
    // coordinates so constructing a global midpoint cannot erase narrow intervals.
    const double u = position(i, a), v = position(i, b);
    const double middle = .5 * (u + v);
    constexpr double halfInverseSqrt3 = .28867513459481288225;
    const double offset = (v - u) * halfInverseSqrt3;
    return .5 * (bezier(i, middle - offset) + bezier(i, middle + offset));
}

double CubicCurve::area(uint32_t first, uint32_t end) const noexcept {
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

double CubicCurve::value(double input) const noexcept KEEL_RT {
    if (!valid() || !finite(input)) {
        return 0;
    }
    const int32_t i = segment(input);
    if (i < 0) {
        return points_[0].output;
    }
    if (static_cast<uint32_t>(i) >= count_ - 1) {
        return points_[count_ - 1].output;
    }
    return bezier(static_cast<uint32_t>(i), position(static_cast<uint32_t>(i), input));
}

double CubicCurve::derivative(double input) const noexcept KEEL_RT {
    if (!valid() || !finite(input)) {
        return 0;
    }
    const int32_t index = segment(input);
    if (index < 0 || static_cast<uint32_t>(index) >= count_ - 1) {
        return 0;
    }
    const auto i = static_cast<uint32_t>(index);
    const double t = position(i, input);
    const double a = controls_[i][0] - points_[i].output;
    const double b = controls_[i][1] - controls_[i][0];
    const double c = points_[i + 1].output - controls_[i][1];
    return 3 * mix(mix(a, b, t), mix(b, c, t), t) * inverseWidths_[i];
}

double CubicCurve::average(double a, double b) const noexcept KEEL_RT {
    if (!valid() || !finite(a) || !finite(b)) {
        return 0;
    }
    const double low = std::min(a, b), high = std::max(a, b);
    const int32_t first = segment(low), last = segment(high);
    if (first == last) {
        return partial(first, low, high);
    }
    constexpr double halfMax = std::numeric_limits<double>::max() * .5;
    const double scale = low < -halfMax || high > halfMax ? .5 : 1;
    const double distance = high * scale - low * scale;
    if (distance == 0) {
        return value(low * .5 + high * .5);
    }
    const auto leftKnot = static_cast<uint32_t>(first + 1), rightKnot = static_cast<uint32_t>(last);
    const double leftAverage = partial(first, low, points_[leftKnot].input);
    const double rightAverage = partial(last, points_[rightKnot].input, high);
    const double leftWeight = (points_[leftKnot].input * scale - low * scale) / distance;
    const double rightWeight = (high * scale - points_[rightKnot].input * scale) / distance;
    const double result =
        leftAverage * leftWeight + rightAverage * rightWeight + area(leftKnot, rightKnot) * scale / distance;
    return std::clamp(result, minimum_, maximum_);
}

} // namespace keel::dsp
