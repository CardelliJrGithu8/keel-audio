#include <keel/dsp/halfband.hpp>
#include <keel/dsp/true_peak.hpp>

#include <cmath>
#include <numbers>

namespace keel::dsp::detail {

void designTruePeakRows(std::uint32_t factor, std::uint32_t tapsPerPhase, double beta,
                        double* rows) noexcept {
    // The prototype has factor * tapsPerPhase + 1 taps at the oversampled rate and is centred on
    // tap factor * tapsPerPhase / 2, which an input sample occupies. Point p of input n takes the
    // taps factor * k + p, k = 0 .. tapsPerPhase - 1, applied to input n - k. Those taps never sit
    // on a multiple of factor from the centre, so the sinc never divides by zero, and the window
    // argument stays inside (-1, 1).
    const double centre = 0.5 * static_cast<double>(factor) * static_cast<double>(tapsPerPhase);
    const double windowScale = 1.0 / besselI0(beta);
    for (std::uint32_t point = 1; point < factor; ++point) {
        double* row = rows + std::size_t{point - 1} * tapsPerPhase;
        double sum = 0.0;
        for (std::uint32_t tap = 0; tap < tapsPerPhase; ++tap) {
            const double index = static_cast<double>(tapsPerPhase - 1 - tap) * static_cast<double>(factor) +
                                 static_cast<double>(point);
            const double offset = index - centre;
            const double phase = std::numbers::pi * offset / static_cast<double>(factor);
            const double u = offset / centre;
            const double window = besselI0(beta * std::sqrt(1.0 - u * u)) * windowScale;
            row[tap] = std::sin(phase) / phase * window;
            sum += row[tap];
        }
        // Unit DC gain per row: a constant reads as itself at every oversampled point.
        for (std::uint32_t tap = 0; tap < tapsPerPhase; ++tap) {
            row[tap] /= sum;
        }
    }
}

} // namespace keel::dsp::detail
