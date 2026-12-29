#include <keel/dsp/window.hpp>

#include <keel/base/assert.hpp>
#include <keel/base/rt_registry.hpp>

#include <cmath>
#include <numbers>
#include <utility>

namespace keel::dsp {

namespace {

constexpr int kN = WindowTable::GridPoints;
constexpr double kNd = static_cast<double>(kN);

/// Quantises a position in [0, 1] to the nearest multiple of 1/N.
[[nodiscard]] double quantiseToGrid(double x) noexcept
{
    return std::round(x * kNd) / kNd;
}

[[nodiscard]] double clampUnit(double x) noexcept
{
    // Comparisons are false for NaN, which therefore clamps to 0.
    if (!(x > 0.0)) {
        return 0.0;
    }
    return x < 1.0 ? x : 1.0;
}

/// Ramp-up/flat/ramp-down window with linear ramps of width `a` (already on the grid).
[[nodiscard]] double trapezoidValue(double a, double p) noexcept
{
    if (a <= 0.0) {
        return 1.0;
    }
    if (p < a) {
        return p / a;
    }
    if (p > 1.0 - a) {
        return (1.0 - p) / a;
    }
    return 1.0;
}

[[nodiscard]] double tukeyValue(double h, double p) noexcept
{
    if (h <= 0.0) {
        return 1.0;
    }
    const double pi = std::numbers::pi;
    if (p < h) {
        return 0.5 * (1.0 - std::cos(pi * p / h));
    }
    if (p > 1.0 - h) {
        return 0.5 * (1.0 - std::cos(pi * (1.0 - p) / h));
    }
    return 1.0;
}

[[nodiscard]] double exponentialValue(double k, double p) noexcept
{
    const double tail = std::exp(-k);
    return (std::exp(-k * p) - tail) / (1.0 - tail);
}

constexpr std::array<BreakPoint, 4> kDefaultBreakpoints{
    BreakPoint{0.0f, 0.0f}, BreakPoint{0.1f, 1.0f}, BreakPoint{0.9f, 1.0f}, BreakPoint{1.0f, 0.0f}};

}  // namespace

double windowValue(WindowType type, float shape01, double p) noexcept
{
    const double shape = clampUnit(static_cast<double>(shape01));
    const double pi = std::numbers::pi;
    switch (type) {
    case WindowType::Hann:
        return 0.5 - 0.5 * std::cos(2.0 * pi * p);
    case WindowType::Hamming:
        return 0.54 - 0.46 * std::cos(2.0 * pi * p);
    case WindowType::Blackman: {
        // 0.42 - 0.5 c + 0.08 (2 c^2 - 1) = (1 - c)(0.34 - 0.16 c): exactly 0 at c = 1.
        const double c = std::cos(2.0 * pi * p);
        return (1.0 - c) * (0.34 - 0.16 * c);
    }
    case WindowType::BlackmanHarris:
        return 0.35875 - 0.48829 * std::cos(2.0 * pi * p) + 0.14128 * std::cos(4.0 * pi * p) -
               0.01168 * std::cos(6.0 * pi * p);
    case WindowType::Gaussian: {
        const double sigma = 0.05 * std::pow(10.0, shape);
        const auto g = [sigma](double q) noexcept {
            const double z = (q - 0.5) / sigma;
            return std::exp(-0.5 * z * z);
        };
        const double g0 = g(0.0);
        return (g(p) - g0) / (1.0 - g0);
    }
    case WindowType::Tukey:
        return tukeyValue(quantiseToGrid(0.5 * shape), p);
    case WindowType::Trapezoid:
        return trapezoidValue(quantiseToGrid(0.5 * shape), p);
    case WindowType::Triangle:
        return 1.0 - std::fabs(2.0 * p - 1.0);
    case WindowType::Lanczos: {
        const double x = 2.0 * p - 1.0;
        if (std::fabs(x) < 1.0e-12) {
            return 1.0;
        }
        if (std::fabs(x) >= 1.0) {
            return 0.0;  // sin(+-pi) is not exactly 0 in floating point; the true value is
        }
        return std::sin(pi * x) / (pi * x);
    }
    case WindowType::Exponential:
        return exponentialValue(1.0 + 9.0 * shape, p);
    case WindowType::ReverseExponential:
        return exponentialValue(1.0 + 9.0 * shape, 1.0 - p);
    case WindowType::Breakpoint:
        return breakpointValue(WindowBank::defaultBreakpointWindow(), p);
    }
    return 0.0;
}

double breakpointValue(std::span<const BreakPoint> points, double p) noexcept
{
    const std::size_t n = points.size();
    KEEL_ASSERT(n >= 2);
    if (n < 2) {
        return 0.0;
    }
    const auto xAt = [&points, n](std::size_t i) noexcept {
        if (i == 0) {
            return 0.0;
        }
        if (i == n - 1) {
            return 1.0;
        }
        return quantiseToGrid(static_cast<double>(points[i].x));
    };
    double result = static_cast<double>(points[n - 1].y);
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const double x0 = xAt(i);
        const double x1 = xAt(i + 1);
        if (p < x0 || p > x1) {
            continue;
        }
        const double y0 = static_cast<double>(points[i].y);
        const double y1 = static_cast<double>(points[i + 1].y);
        // Later segments overwrite earlier ones, so a coincident x behaves as a step.
        result = (x1 > x0) ? y0 + (y1 - y0) * ((p - x0) / (x1 - x0)) : y1;
    }
    return result;
}

keel::base::Status validateBreakPoints(std::span<const BreakPoint> points) noexcept
{
    if (points.size() < 2) {
        return keel::base::baseError(keel::base::BaseError::InvalidArgument, "breakpoint window needs at least two points");
    }
    float previousX = 0.0f;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const BreakPoint& bp = points[i];
        if (!std::isfinite(bp.x) || !std::isfinite(bp.y)) {
            return keel::base::baseError(keel::base::BaseError::InvalidArgument, "breakpoint coordinates must be finite");
        }
        if (bp.x < 0.0f || bp.x > 1.0f || bp.y < 0.0f || bp.y > 1.0f) {
            return keel::base::baseError(keel::base::BaseError::InvalidArgument, "breakpoint coordinates must lie in [0, 1]");
        }
        if (i > 0 && bp.x < previousX) {
            return keel::base::baseError(keel::base::BaseError::InvalidArgument, "breakpoint x coordinates must be ascending");
        }
        previousX = bp.x;
    }
    return keel::base::Status::success();
}

// ---------------------------------------------------------------------------------------------
// WindowTable

WindowTable::WindowTable(WindowType type, float shape01)
{
    double values[static_cast<std::size_t>(kN) + 1];
    if (isSymmetricWindow(type)) {
        for (int k = 0; k <= kN / 2; ++k) {
            const double v = windowValue(type, shape01, static_cast<double>(k) / kNd);
            values[static_cast<std::size_t>(k)] = v;
            values[static_cast<std::size_t>(kN - k)] = v;
        }
    } else {
        for (int k = 0; k <= kN; ++k) {
            values[static_cast<std::size_t>(k)] = windowValue(type, shape01, static_cast<double>(k) / kNd);
        }
    }
    assign(values);
}

WindowTable::WindowTable(std::span<const BreakPoint> points)
{
    KEEL_ASSERT(validateBreakPoints(points).ok());
    double values[static_cast<std::size_t>(kN) + 1];
    for (int k = 0; k <= kN; ++k) {
        values[static_cast<std::size_t>(k)] = breakpointValue(points, static_cast<double>(k) / kNd);
    }
    assign(values);
}

void WindowTable::assign(const double* gridValues)
{
    table_.assign(static_cast<std::size_t>(kN) + 2, 0.0f);
    double sum = 0.0;
    double sumSquared = 0.0;
    for (int k = 0; k < kN; ++k) {
        const double v = gridValues[static_cast<std::size_t>(k)];
        table_[static_cast<std::size_t>(k)] = static_cast<float>(v);
        sum += v;
        sumSquared += v * v;
    }
    const float last = static_cast<float>(gridValues[static_cast<std::size_t>(kN)]);
    table_[static_cast<std::size_t>(kN)] = last;
    table_[static_cast<std::size_t>(kN) + 1] = last;
    sum_ = sum;
    sumSquared_ = sumSquared;
    mean_ = sum / kNd;
    rms_ = std::sqrt(sumSquared / kNd);
}

// ---------------------------------------------------------------------------------------------
// WindowBank

WindowBank::WindowBank()
{
    tables_.reserve(static_cast<std::size_t>(TableCount));
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        const std::size_t firstIndex = static_cast<std::size_t>(t * ShapeSteps);
        if (type == WindowType::Breakpoint) {
            for (int step = 0; step < ShapeSteps; ++step) {
                indexToTable_[firstIndex + static_cast<std::size_t>(step)] =
                    static_cast<std::uint16_t>(tables_.size());
                tables_.emplace_back(defaultBreakpointWindow());
            }
        } else if (isShapedWindow(type)) {
            for (int step = 0; step < ShapeSteps; ++step) {
                indexToTable_[firstIndex + static_cast<std::size_t>(step)] =
                    static_cast<std::uint16_t>(tables_.size());
                tables_.emplace_back(type, shapeValue(step));
            }
        } else {
            const auto shared = static_cast<std::uint16_t>(tables_.size());
            tables_.emplace_back(type, 0.0f);
            for (int step = 0; step < ShapeSteps; ++step) {
                indexToTable_[firstIndex + static_cast<std::size_t>(step)] = shared;
            }
        }
    }
    KEEL_ASSERT(tables_.size() == static_cast<std::size_t>(TableCount));
}

const WindowTable& WindowBank::table(std::uint16_t index) const noexcept KEEL_RT
{
    KEEL_EXPECT(index < IndexCount);
    return tables_[indexToTable_[index]];
}

keel::base::Status WindowBank::setBreakpointWindow(int step, std::span<const BreakPoint> points)
{
    KEEL_ASSERT(!keel::base::rtreg::isCurrentThreadRealtime());
    if (step < 0 || step >= ShapeSteps) {
        return keel::base::baseError(keel::base::BaseError::InvalidArgument, "breakpoint slot out of range");
    }
    if (const keel::base::Status valid = validateBreakPoints(points); !valid) {
        return valid;
    }
    WindowTable replacement(points);
    const std::uint16_t slot = index(WindowType::Breakpoint, shapeValue(step));
    tables_[indexToTable_[slot]] = std::move(replacement);
    return keel::base::Status::success();
}

std::span<const BreakPoint> WindowBank::defaultBreakpointWindow() noexcept KEEL_RT
{
    return std::span<const BreakPoint>(kDefaultBreakpoints.data(), kDefaultBreakpoints.size());
}

std::size_t WindowBank::footprintBytes() const noexcept KEEL_RT
{
    std::size_t bytes = tables_.capacity() * sizeof(WindowTable);
    for (const WindowTable& t : tables_) {
        bytes += t.footprintBytes();
    }
    return bytes;
}

// ---------------------------------------------------------------------------------------------
// Overlap-add helpers

namespace {

[[nodiscard]] double overlapAddSum(const WindowTable& table, int length, int hop, bool squared, int n) noexcept
{
    double s = 0.0;
    for (int j = n; j < length; j += hop) {
        const double v = static_cast<double>(table.at(static_cast<float>(j) / static_cast<float>(length)));
        s += squared ? v * v : v;
    }
    return s;
}

[[nodiscard]] bool overlapArgumentsValid(int length, int hop) noexcept
{
    const bool valid = length > 0 && hop > 0 && hop <= length;
    KEEL_ASSERT(valid);
    return valid;
}

}  // namespace

double overlapAddGain(const WindowTable& table, int length, int hop, bool squared) noexcept
{
    if (!overlapArgumentsValid(length, hop)) {
        return 0.0;
    }
    double total = 0.0;
    for (int n = 0; n < hop; ++n) {
        total += overlapAddSum(table, length, hop, squared, n);
    }
    return total / static_cast<double>(hop);
}

double overlapAddDeviation(const WindowTable& table, int length, int hop, bool squared) noexcept
{
    if (!overlapArgumentsValid(length, hop)) {
        return 0.0;
    }
    const double mean = overlapAddGain(table, length, hop, squared);
    if (mean == 0.0) {
        return 0.0;
    }
    double worst = 0.0;
    for (int n = 0; n < hop; ++n) {
        const double d = std::fabs(overlapAddSum(table, length, hop, squared, n) - mean);
        worst = d > worst ? d : worst;
    }
    return worst / mean;
}

}  // namespace keel::dsp
