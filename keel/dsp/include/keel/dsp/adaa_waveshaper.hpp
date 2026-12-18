#pragma once

#include <keel/base/assert.hpp>
#include <keel/dsp/cubic_curve.hpp>

#include <concepts>
#include <limits>

namespace keel::dsp {

/// First-order ADAA for a prepared user-defined curve. One history/owner per channel; curve
/// storage is borrowed, immutable and may be shared. No allocation, locks, I/O or libm on RT.
/// Float/double samples, double arithmetic. Linear response (1+z^-1)/2: half-sample nominal
/// delay AND high-frequency attenuation, not a transparent delay or feedback compensation.
/// For curves with value(0)==0 a stopped input leaves at most one sample of tail; other curves
/// can produce DC. Non-finite input emits zero and resets history. Unprepared emits zero.
template <class Sample = float, class Curve = PiecewiseCurve>
    requires((std::same_as<Sample, float> || std::same_as<Sample, double>) &&
             (std::same_as<Curve, PiecewiseCurve> || std::same_as<Curve, CubicCurve>))
class AdaaWaveshaper {
public:
    static constexpr double kNominalDelaySamples = .5;

    /// Failure preserves the old binding/state. Curve must outlive this borrower and stay immutable.
    [[nodiscard]] base::Status prepare(const base::NonRealtime&, const Curve& curve) noexcept {
        return restart(curve);
    }
    /// Single audio owner may bind an already prepared curve without allocation. Abrupt reset;
    /// no curve morphing or ownership transfer. Retire old storage only after all borrowers stop.
    [[nodiscard]] base::Status restart(const Curve& curve) noexcept {
        if (!curve.valid()) {
            return base::baseError(base::BaseError::NotPrepared, "waveshaper curve is not prepared");
        }
        curve_ = &curve;
        reset();
        return {};
    }

    // The members below are Realtime but carry no KEEL_RT: inline template members stay unannotated so
    // that Clang infers their effects per instantiation and checks them from every KEEL_RT caller
    // (docs/CODING_STANDARD.md, RS-7).

    void reset(Sample previousInput = Sample{0}) noexcept {
        previous_ = finite(previousInput) ? static_cast<double>(previousInput) : 0;
    }
    [[nodiscard]] Sample transfer(Sample input) const noexcept {
        return curve_ ? static_cast<Sample>(curve_->value(static_cast<double>(input))) : Sample{0};
    }
    [[nodiscard]] Sample tick(Sample input) noexcept {
        if (!curve_ || !finite(input)) {
            previous_ = 0;
            return Sample{0};
        }
        const double before = previous_;
        previous_ = static_cast<double>(input);
        return static_cast<Sample>(curve_->average(before, previous_));
    }
    /// Valid disjoint buffers or exactly in-place; partial overlap is unsupported. Zero frames
    /// preserve state and allow null pointers. Work/state advance per sample, not per block.
    void process(const Sample* input, Sample* output, uint32_t frames) noexcept {
        if (frames == 0) {
            return;
        }
        KEEL_EXPECT(input != nullptr && output != nullptr);
        if (!input || !output) {
            return;
        }
        for (uint32_t f = 0; f < frames; ++f) {
            output[f] = tick(input[f]);
        }
    }

private:
    static bool finite(Sample x) noexcept {
        constexpr Sample bound = std::numeric_limits<Sample>::max();
        return x >= -bound && x <= bound;
    }
    const Curve* curve_ = nullptr;
    double previous_ = 0;
};

} // namespace keel::dsp
