#pragma once

#include <keel/base/assert.hpp>

#include <concepts>
#include <cstdint>
#include <limits>

namespace keel::dsp {

enum class ClipCurve : std::uint8_t { Hard, SoftCubic };

/// First-order antiderivative antialiasing for a hard or cubic soft clip at +/-1.
/// Threads: Realtime, single owner per channel; Control may construct/reset while stopped.
/// No preparation, allocation, locks or libm. Constant work per sample, one previous input.
/// Float and double samples are supported; arithmetic uses double. Exact in-place or disjoint
/// buffers only. State advances per sample, independently of block boundaries (including zero).
///
/// The output averages the transfer curve over the segment between consecutive inputs. Hard
/// clipping uses clamp(x,-1,1); SoftCubic uses 1.5*x-0.5*x^3 inside [-1,1], saturated outside.
/// This reduces aliasing but is not alias-free. In the linear limit the response is (1+z^-1)/2:
/// nominal delay 0.5 sample AND high-frequency attenuation. It is not a transparent limiter or
/// an automatically compensated feedback element. A stopped signal has at most one sample tail.
/// Reset seeds the previous input (zero by default). NaN/infinity produce zero and clear history;
/// every finite input, including the sample type's extremes, produces a finite output in [-1,1].
/// See docs/NONLINEAR_DSP.md for derivation, tolerances, measurements and integration limits.
template <class Sample = float>
    requires (std::same_as<Sample, float> || std::same_as<Sample, double>)
class AdaaClipper {
public:
    explicit AdaaClipper(ClipCurve curve = ClipCurve::Hard) noexcept : curve_(curve) {}

    static constexpr double kNominalDelaySamples = 0.5;

    [[nodiscard]] ClipCurve curve() const noexcept { return curve_; }

    // The members below are Realtime but carry no KEEL_RT: inline template members stay unannotated so
    // that Clang infers their effects per instantiation and checks them from every KEEL_RT caller
    // (docs/CODING_STANDARD.md, RS-7).

    void reset(Sample previousInput = Sample{0}) noexcept {
        previous_ = finite(previousInput) ? static_cast<double>(previousInput) : 0.0;
    }

    /// Memoryless transfer, useful for curve displays and reference comparisons. Same finite
    /// input handling as tick(), but does not advance history. SoftCubic has small-signal gain 1.5.
    [[nodiscard]] Sample transfer(Sample input) const noexcept {
        if (!finite(input)) {
            return Sample{0};
        }
        const double x = static_cast<double>(input);
        if (x <= -1.0) {
            return Sample{-1};
        }
        if (x >= 1.0) {
            return Sample{1};
        }
        return static_cast<Sample>(curve_ == ClipCurve::SoftCubic ? x * (1.5 - 0.5 * x * x) : x);
    }

    [[nodiscard]] Sample tick(Sample input) noexcept {
        if (!finite(input)) {
            previous_ = 0.0;
            return Sample{0};
        }
        const double current = static_cast<double>(input);
        const double before = previous_;
        previous_ = current;
        if (current == before) {
            return transfer(input);
        }
        const double low = current < before ? current : before;
        const double high = current < before ? before : current;
        if (low >= 1.0) {
            return Sample{1};
        }
        if (high <= -1.0) {
            return Sample{-1};
        }
        if (low >= -1.0 && high <= 1.0) {
            return static_cast<Sample>(interiorAverage(low, high));
        }
        // Split the segment at the clipping joins. Weighted local averages avoid subtracting
        // nearly equal antiderivatives; halved distances prevent overflow even at +/-DBL_MAX.
        const double distance = high * 0.5 - low * 0.5;
        const double a = low < -1.0 ? -1.0 : low;
        const double b = high > 1.0 ? 1.0 : high;
        double result = interiorAverage(a, b) * ((b - a) * 0.5 / distance);
        if (low < -1.0) {
            result -= (-0.5 - low * 0.5) / distance;
        }
        if (high > 1.0) {
            result += (high * 0.5 - 0.5) / distance;
        }
        // Only round-off can put this convex average outside the transfer's range.
        return static_cast<Sample>(result < -1.0 ? -1.0 : (result > 1.0 ? 1.0 : result));
    }

    /// Valid input/output buffers for frames > 0; null pointers are allowed for an empty call.
    void process(const Sample* input, Sample* output, std::uint32_t frames) noexcept {
        if (frames == 0) {
            return;
        }
        KEEL_EXPECT(input != nullptr && output != nullptr);
        if (input == nullptr || output == nullptr) {
            return;
        }
        for (std::uint32_t frame = 0; frame < frames; ++frame) {
            output[frame] = tick(input[frame]);
        }
    }

private:
    [[nodiscard]] double interiorAverage(double a, double b) const noexcept {
        // Factored divided differences of x^2/2 and 3*x^2/4-x^4/8, valid also at a == b.
        return curve_ == ClipCurve::SoftCubic ? (a + b) * (0.75 - 0.125 * (a * a + b * b)) : (a + b) * 0.5;
    }

    [[nodiscard]] static bool finite(Sample input) noexcept {
        constexpr Sample limit = std::numeric_limits<Sample>::max();
        return input >= -limit && input <= limit;
    }

    ClipCurve curve_ = ClipCurve::Hard;
    double previous_ = 0.0;
};

} // namespace keel::dsp
