#include <keel/dsp/adaa_waveshaper.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace keel;
namespace {
constexpr uint32_t kFrames = 32768;
double aliasDb(const base::NonRealtime& nrt, const std::vector<float>& input, uint32_t fundamental) {
    dsp::RealFft fft(nrt, kFrames);
    std::vector<dsp::Complex> spectrum(fft.bins());
    fft.forward(input, spectrum);
    double noise = 0;
    for (uint32_t bin = 1; bin < spectrum.size(); ++bin) {
        if (bin % fundamental != 0 || (bin / fundamental) % 2 == 0) {
            noise += static_cast<double>(spectrum[bin].magnitudeSquared());
        }
    }
    return 10 * std::log10(std::fmax(1e-30, noise / static_cast<double>(spectrum[fundamental].magnitudeSquared())));
}
} // namespace

KEEL_TEST(dsp_piecewise_waveshaper_alias_reduction_table) {
    base::NonRealtime nrt;
    const dsp::CurvePoint hard[] = {{-1, -1}, {1, 1}};
    const dsp::CurvePoint folding[] = {{-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}};
    std::vector<float> memoryless(kFrames), antialiased(kFrames);
    std::puts("Piecewise ADAA: 48000 Hz, 32768 coherent samples, alias power relative to own fundamental");
    std::puts("curve,frequency_hz,drive,memoryless_alias_db,adaa_alias_db,reduction_db");
    for (const auto points :
         {std::span<const dsp::CurvePoint>(hard), std::span<const dsp::CurvePoint>(folding)}) {
        dsp::PiecewiseCurve curve;
        KEEL_REQUIRE(curve.prepare(nrt, points));
        dsp::AdaaWaveshaper<float> unit;
        KEEL_REQUIRE(unit.prepare(nrt, curve));
        for (uint32_t bin : {683u, 2731u, 5461u}) {
            for (double drive : {2., 4.}) {
                const double omega = 2 * std::numbers::pi * bin / kFrames;
                unit.reset(static_cast<float>(drive * std::sin(-omega)));
                for (uint32_t i = 0; i < kFrames; ++i) {
                    const auto value = static_cast<float>(drive * std::sin(omega * i));
                    memoryless[i] = unit.transfer(value);
                    antialiased[i] = unit.tick(value);
                }
                const double raw = aliasDb(nrt, memoryless, bin), filtered = aliasDb(nrt, antialiased, bin);
                std::printf("%s,%.6f,%.1f,%.6f,%.6f,%.6f\n", points.size() == 2 ? "hard" : "folding",
                            48000. * bin / kFrames, drive, raw, filtered, raw - filtered);
                KEEL_CHECK(std::isfinite(raw) && std::isfinite(filtered));
                KEEL_CHECK(raw - filtered >= 6.);
            }
        }
    }
}
