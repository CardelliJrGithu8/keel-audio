#include <keel/dsp/rate_conversion_plan.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>

using namespace keel;

KEEL_TEST(dsp_rate_plan_dense_frequency_and_interphase_response) {
    base::NonRealtime nrt;
    std::puts("SRC dense DTFT: 17 interphases, 257 frequencies per band; amplitude dB");
    std::puts("input_rate,output_rate,max_passband_error_db,max_stopband_db");
    for (auto rates : {std::pair{44100u, 48000u},
                       {48000u, 44100u},
                       {96000u, 44100u},
                       {44100u, 96000u},
                       {96000u, 48000u},
                       {48000u, 96000u},
                       {7u, 11u},
                       {8u, 1u},
                       {1u, 8u}}) {
        dsp::RateConversionPlan plan;
        KEEL_REQUIRE(plan.prepare(nrt, rates.first, rates.second));
        const double scale = std::min(1.0, static_cast<double>(rates.second) / rates.first);
        double pass = 0, stop = -300;
        for (uint32_t p = 0; p < 17; ++p) {
            const double phase = (static_cast<double>(p) + .37) / 17 * dsp::RateConversionPlan::kPhases;
            const auto a = plan.phase(static_cast<uint32_t>(phase));
            const auto b = plan.phase(static_cast<uint32_t>(phase) + 1);
            const double blend = phase - std::floor(phase);
            for (int band = 0; band < (scale < 1 ? 2 : 1); ++band) {
                for (uint32_t f = 0; f <= 256; ++f) {
                    const double frequency = band == 0 ? .9 * scale * f / 256 : scale + (1 - scale) * f / 256;
                    const double omega = std::numbers::pi * frequency;
                    const double cosine = std::cos(omega), sine = std::sin(omega);
                    double real = 0, imag = 0, zr = 1, zi = 0;
                    for (uint32_t k = 0; k < a.size(); ++k) {
                        const double weight = a[k] * (1 - blend) + b[k] * blend;
                        real += weight * zr;
                        imag += weight * zi;
                        const double next = zr * cosine - zi * sine;
                        zi = zr * sine + zi * cosine;
                        zr = next;
                    }
                    const double db = 10 * std::log10(std::max(real * real + imag * imag, 1e-30));
                    if (band == 0) {
                        pass = std::max(pass, std::abs(db));
                    } else {
                        stop = std::max(stop, db);
                    }
                }
            }
        }
        std::printf("%u,%u,%.9f,%.6f\n", rates.first, rates.second, pass, stop);
        KEEL_CHECK(pass <= .01);
        if (scale < 1) {
            KEEL_CHECK(stop <= -100);
        }
    }
}
