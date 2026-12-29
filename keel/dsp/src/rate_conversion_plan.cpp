#include <keel/base/rt_guard.hpp>
#include <keel/dsp/rate_conversion_plan.hpp>

#include <algorithm>
#include <cmath>
#include <new>
#include <numbers>

namespace keel::dsp {
namespace {
// Original bounded evaluation of I0's power series; used only while designing the plan.
double i0(double x) noexcept {
    double sum = 1, term = 1;
    for (int k = 1; k <= 64; ++k) {
        const double q = x / (2.0 * k);
        term *= q * q;
        sum += term;
        if (term <= sum * 1e-17) {
            break;
        }
    }
    return sum;
}
} // namespace

base::Status RateConversionPlan::prepare(const base::NonRealtime&, uint32_t inputRate, uint32_t outputRate,
                                         uint64_t maxTableBytes) noexcept {
    base::guard::check(base::guard::Violation::Allocation);
    if (inputRate == 0 || outputRate == 0 || inputRate > 1000000000 || outputRate > 1000000000 ||
        uint64_t{outputRate} * 8 < inputRate || uint64_t{inputRate} * 8 < outputRate) {
        return base::baseError(base::BaseError::InvalidArgument, "invalid rate conversion ratio");
    }
    const double scale = std::min(1.0, static_cast<double>(outputRate) / inputRate);
    const uint32_t radius = static_cast<uint32_t>(std::ceil(96.0 / scale));
    const uint32_t count = radius * 2 + 1;
    const uint64_t values = uint64_t{kPhases + 1} * count;
    if (values * sizeof(double) > maxTableBytes) {
        return base::baseError(base::BaseError::Capacity, "rate conversion table exceeds budget");
    }
    auto coefficients = std::unique_ptr<double[]>(new (std::nothrow) double[static_cast<size_t>(values)]);
    if (!coefficients) {
        return base::baseError(base::BaseError::OutOfMemory, "rate conversion table allocation failed");
    }
    constexpr double beta = 12;
    const double windowScale = 1.0 / i0(beta);
    const double cutoff = 0.94 * scale;
    for (uint32_t p = 0; p <= kPhases; ++p) {
        double* row = coefficients.get() + uint64_t{p} * count;
        const double fraction = static_cast<double>(p) / kPhases;
        double sum = 0;
        for (uint32_t k = 0; k < count; ++k) {
            const double distance = static_cast<double>(k) - radius - fraction;
            const double u = distance / radius;
            const double window = std::abs(u) >= 1 ? 0 : i0(beta * std::sqrt(1 - u * u)) * windowScale;
            const double sinc = distance == 0 ? cutoff
                                              : std::sin(std::numbers::pi * cutoff * distance) /
                                                    (std::numbers::pi * distance);
            row[k] = sinc * window;
            sum += row[k];
        }
        for (uint32_t k = 0; k < count; ++k) {
            row[k] /= sum;
        }
    }
    coefficients_ = std::move(coefficients);
    inputRate_ = inputRate;
    outputRate_ = outputRate;
    radius_ = radius;
    return {};
}

std::span<const double> RateConversionPlan::phase(uint32_t index) const noexcept KEEL_RT {
    if (!valid() || index > kPhases) {
        return {};
    }
    return {coefficients_.get() + uint64_t{index} * taps(), taps()};
}

base::Result<uint64_t> RateConversionPlan::outputFrames(uint64_t inputFrames) const noexcept KEEL_RT {
    if (!valid()) {
        return base::baseError(base::BaseError::NotPrepared, "rate plan is not prepared");
    }
    if (inputFrames > kMaxInputFrames) {
        return base::baseError(base::BaseError::Capacity, "rate conversion stream limit");
    }
    return (inputFrames / inputRate_) * outputRate_ +
           ((inputFrames % inputRate_) * outputRate_ + inputRate_ - 1) / inputRate_;
}

} // namespace keel::dsp
