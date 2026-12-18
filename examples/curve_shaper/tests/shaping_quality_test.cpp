#include <keel/dsp/fft.hpp>
#include <keel/testing/test.hpp>

#include "../shaping_path.hpp"

#include <cmath>
#include <complex>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace keel;
namespace {
constexpr uint32_t kFrames = 32768;
std::vector<float> tone(uint32_t bin, double amplitude = 1) {
    std::vector<float> result(kFrames);
    for (uint32_t i = 0; i < kFrames; ++i) {
        result[i] = static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * bin * i / kFrames));
    }
    return result;
}
template <class Curve>
bool periodic(examples::ShapingPath<Curve>& path, const std::vector<float>& input, std::vector<float>& output,
              double drive) {
    // Two identical periods. The first fills every FIR, padding and ADAA history;
    // the second starts at a periodic boundary and excludes startup leakage.
    for (uint32_t period = 0; period < 2; ++period) {
        for (uint32_t at = 0; at < kFrames; at += 512) {
            if (!path.process(0, input.data() + at, output.data() + at, 512, drive)) {
                return false;
            }
        }
    }
    return true;
}
struct Spectrum {
    double aliasDb = 0, fundamental = 0, peak = 0;
};
Spectrum spectrum(const base::NonRealtime& nrt, const std::vector<float>& input, uint32_t fundamental) {
    dsp::RealFft fft(nrt, kFrames);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(input, bins);
    double noise = 0;
    for (uint32_t i = 1; i < bins.size(); ++i) {
        if (i % fundamental != 0 || (i / fundamental) % 2 == 0) {
            noise += static_cast<double>(bins[i].magnitudeSquared());
        }
    }
    const double power = static_cast<double>(bins[fundamental].magnitudeSquared());
    double peak = 0;
    for (float x : input) {
        peak = std::fmax(peak, std::abs(x));
    }
    return {10 * std::log10(std::fmax(1e-30, noise / power)), 2 * std::sqrt(power) / kFrames, peak};
}
std::complex<double> component(const std::vector<float>& x, uint32_t bin) {
    std::complex<double> sum{};
    const double omega = 2 * std::numbers::pi * bin / kFrames;
    for (uint32_t i = 0; i < kFrames; ++i) {
        sum += static_cast<double>(x[i]) * std::complex<double>(std::cos(omega * i), -std::sin(omega * i));
    }
    return sum * (2. / kFrames);
}
template <class Curve>
void measure(testing::Context& ctx, std::span<const dsp::CurvePoint> points, const char* name) {
    base::NonRealtime nrt;
    Curve curve;
    KEEL_REQUIRE(curve.prepare(nrt, points));
    std::vector<float> output(kFrames);
    for (uint32_t bin : {683u, 2731u, 5461u}) {
        const auto input = tone(bin);
        for (double drive : {2., 4.}) {
            double baseline = 0;
            for (uint32_t factor : {1u, 2u, 4u}) {
                for (bool adaa : {false, true}) {
                    examples::ShapingPath<Curve> path;
                    KEEL_REQUIRE(path.prepare(nrt, curve, 1, factor, 512, adaa));
                    KEEL_REQUIRE(periodic(path, input, output, drive));
                    const auto result = spectrum(nrt, output, bin);
                    if (factor == 1 && !adaa) {
                        baseline = result.aliasDb;
                    }
                    std::printf("%s,%u,%s,%.6f,%.1f,%.6f,%.9f,%.9f,%.6f,%.6f\n", name, factor,
                                adaa ? "adaa" : "memoryless", 48000. * bin / kFrames, drive, result.aliasDb,
                                result.fundamental, result.peak, path.nominalDelaySamples(),
                                baseline - result.aliasDb);
                    KEEL_CHECK(std::isfinite(result.aliasDb) && result.fundamental > 0 &&
                               std::isfinite(result.peak));
                    if (factor == 4 && adaa) {
                        KEEL_CHECK(baseline - result.aliasDb >= 12);
                    }
                }
            }
        }
    }
}
} // namespace

KEEL_TEST(dsp_oversampled_shaping_matched_alias_table) {
    const dsp::CurvePoint saturation[] = {{-1, -1}, {1, 1}};
    const dsp::CurvePoint folder[] = {{-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}};
    std::puts("Matched transfer: 48000 Hz, 32768 measured samples after one full periodic warmup");
    std::puts("curve,factor,method,frequency_hz,drive,alias_db,fundamental_amplitude,peak,nominal_delay_"
              "samples,reduction_vs_1x_memoryless_db");
    measure<dsp::PiecewiseCurve>(ctx, saturation, "hard");
    measure<dsp::CubicCurve>(ctx, saturation, "soft");
    measure<dsp::PiecewiseCurve>(ctx, folder, "linear_folder");
    measure<dsp::CubicCurve>(ctx, folder, "cubic_folder");
}

KEEL_TEST(dsp_oversampled_shaping_linear_gain_and_fractional_delay) {
    base::NonRealtime nrt;
    dsp::PiecewiseCurve curve;
    const dsp::CurvePoint points[] = {{-16, -16}, {16, 16}};
    KEEL_REQUIRE(curve.prepare(nrt, points));
    std::vector<float> output(kFrames);
    std::puts("factor,frequency_hz,memoryless_gain_db,adaa_gain_db,expected_relative_gain_db,relative_"
              "complex_error,nominal_delay_samples");
    for (uint32_t factor : {1u, 2u, 4u}) {
        for (uint32_t bin : {683u, 2731u, 5461u, 10923u, 13653u}) {
            const auto input = tone(bin, .1);
            std::complex<double> measured[2]{};
            for (uint32_t adaa = 0; adaa < 2; ++adaa) {
                examples::ShapingPath<dsp::PiecewiseCurve> path;
                KEEL_REQUIRE(path.prepare(nrt, curve, 1, factor, 512, adaa != 0));
                KEEL_REQUIRE(periodic(path, input, output, 1));
                measured[adaa] = component(output, bin) / component(input, bin);
            }
            const double omega = 2 * std::numbers::pi * bin / kFrames;
            const auto expected = std::polar(std::cos(omega / (2 * factor)), -omega / (2 * factor));
            const double error = std::abs(measured[1] / measured[0] - expected);
            const double delay = (factor == 1 ? 0 : (factor == 2 ? 31 : 47)) + .5 / factor;
            std::printf("%u,%.6f,%.6f,%.6f,%.6f,%.9g,%.6f\n", factor, 48000. * bin / kFrames,
                        20 * std::log10(std::abs(measured[0])), 20 * std::log10(std::abs(measured[1])),
                        20 * std::log10(std::abs(expected)), error, delay);
            KEEL_CHECK(error <= 2e-4);
            // Also check absolute phase, so an accidentally missing cascade padding delay fails.
            KEEL_CHECK(std::abs(std::arg(measured[1] * std::polar(1., omega * delay))) <= 2e-4);
        }
    }
}
