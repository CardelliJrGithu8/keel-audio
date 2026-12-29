// FFT v0 against a direct DFT, round trips, the real-input wrapper and Parseval's identity.

#include <keel/dsp/fft.hpp>
#include <keel/simd/dispatch.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <numbers>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;
using keel::dsp::Complex;

namespace {

std::vector<Complex> naiveDft(const std::vector<Complex>& in) {
    const std::size_t n = in.size();
    std::vector<Complex> out(n);
    for (std::size_t k = 0; k < n; ++k) {
        double re = 0.0;
        double im = 0.0;
        for (std::size_t t = 0; t < n; ++t) {
            const double angle = -2.0 * std::numbers::pi * static_cast<double>(k * t) / static_cast<double>(n);
            re += static_cast<double>(in[t].re) * std::cos(angle) - static_cast<double>(in[t].im) * std::sin(angle);
            im += static_cast<double>(in[t].re) * std::sin(angle) + static_cast<double>(in[t].im) * std::cos(angle);
        }
        out[k] = Complex{static_cast<float>(re), static_cast<float>(im)};
    }
    return out;
}

std::vector<Complex> pseudoRandom(std::size_t n, uint32_t seed) {
    std::vector<Complex> data(n);
    uint32_t state = seed;
    for (Complex& c : data) {
        state = state * 1664525u + 1013904223u;
        c.re = static_cast<float>(state >> 8) / 16777216.0f - 0.5f;
        state = state * 1664525u + 1013904223u;
        c.im = static_cast<float>(state >> 8) / 16777216.0f - 0.5f;
    }
    return data;
}

} // namespace

KEEL_TEST(dsp_fft_matches_a_direct_dft_and_inverts) {
    const NonRealtime nrt;
    for (uint32_t n = 2; n <= 1024; n *= 2) { // every pass structure: first pass alone, fused passes, a closing radix-2 stage
        dsp::Fft fft(nrt, n);
        KEEL_REQUIRE(fft.valid());
        const std::vector<Complex> input = pseudoRandom(n, n);
        const std::vector<Complex> expected = naiveDft(input);
        std::vector<Complex> output(n);
        fft.forward(input, output);
        float worst = 0.0f;
        for (uint32_t k = 0; k < n; ++k) {
            worst = std::fmax(worst, std::fabs(output[k].re - expected[k].re));
            worst = std::fmax(worst, std::fabs(output[k].im - expected[k].im));
        }
        KEEL_CHECK(worst < 1e-4f * static_cast<float>(n));

        std::vector<Complex> back(n);
        fft.inverse(output, back);
        float roundTrip = 0.0f;
        for (uint32_t i = 0; i < n; ++i) {
            roundTrip = std::fmax(roundTrip, std::fabs(back[i].re - input[i].re));
            roundTrip = std::fmax(roundTrip, std::fabs(back[i].im - input[i].im));
        }
        KEEL_CHECK(roundTrip < 1e-5f);

        // In place works too.
        std::vector<Complex> inPlace = input;
        fft.forward(inPlace, inPlace);
        KEEL_CHECK_NEAR(inPlace[1].re, output[1].re, 1e-6f);
    }
}

KEEL_TEST(dsp_real_fft_finds_a_tone_and_round_trips) {
    const NonRealtime nrt;
    constexpr uint32_t n = 1024;
    dsp::RealFft fft(nrt, n);
    KEEL_REQUIRE_EQ(fft.bins(), 513u);
    std::vector<float> signal(n);
    for (uint32_t i = 0; i < n; ++i) {
        signal[i] = 0.5f * std::sin(2.0f * std::numbers::pi_v<float> * 16.0f * static_cast<float>(i) / n) + 0.25f;
    }
    std::vector<Complex> spectrum(fft.bins());
    fft.forward(signal, spectrum);
    KEEL_CHECK_NEAR(spectrum[0].re / n, 0.25f, 1e-4f);                              // DC
    KEEL_CHECK_NEAR(std::sqrt(spectrum[16].magnitudeSquared()) / n, 0.25f, 1e-4f); // half the amplitude per side
    KEEL_CHECK(std::sqrt(spectrum[17].magnitudeSquared()) / n < 1e-4f);
    KEEL_CHECK(dsp::magnitudeToDecibels(1.0f) == 0.0f);
    KEEL_CHECK_NEAR(dsp::magnitudeToDecibels(0.1f), -20.0f, 1e-4f);
    KEEL_CHECK_EQ(dsp::magnitudeToDecibels(0.0f), -200.0f);

    std::vector<float> back(n);
    fft.inverse(spectrum, back);
    float worst = 0.0f;
    for (uint32_t i = 0; i < n; ++i) {
        worst = std::fmax(worst, std::fabs(back[i] - signal[i]));
    }
    KEEL_CHECK(worst < 1e-5f);

    // Parseval: sum |x|^2 == (1 / N) sum |X|^2 (counting the mirrored half).
    double timeEnergy = 0.0;
    for (const float v : signal) {
        timeEnergy += static_cast<double>(v) * static_cast<double>(v);
    }
    double frequencyEnergy = static_cast<double>(spectrum[0].magnitudeSquared()) + static_cast<double>(spectrum[512].magnitudeSquared());
    for (uint32_t k = 1; k < 512; ++k) {
        frequencyEnergy += 2.0 * static_cast<double>(spectrum[k].magnitudeSquared());
    }
    KEEL_CHECK_NEAR(frequencyEnergy / n, timeEnergy, 1e-2 * timeEnergy);
}

KEEL_TEST(dsp_fft_transforms_are_realtime_safe) {
    const NonRealtime nrt;
    dsp::RealFft fft(nrt, 512);
    std::vector<float> signal(512, 0.25f);
    std::vector<Complex> spectrum(fft.bins());
    std::vector<float> back(512);
    KEEL_CHECK_REALTIME_SAFE("real fft forward and inverse", [&]() noexcept {
        fft.forward(signal, spectrum);
        fft.inverse(spectrum, back);
    });
    KEEL_CHECK_NEAR(back[100], 0.25f, 1e-5f);
}

KEEL_TEST(dsp_real_fft_matches_the_complex_transform_at_every_size) {
    const NonRealtime nrt;
    for (uint32_t n = 4; n <= 8192; n *= 2) {
        dsp::RealFft real(nrt, n);
        dsp::Fft complex(nrt, n);
        KEEL_REQUIRE(real.valid());
        const std::vector<Complex> noise = pseudoRandom(n, 7 * n);
        std::vector<float> signal(n);
        std::vector<Complex> asComplex(n);
        for (uint32_t i = 0; i < n; ++i) {
            signal[i] = noise[i].re;
            asComplex[i] = Complex{noise[i].re, 0.0f};
        }
        std::vector<Complex> expected(n);
        complex.forward(asComplex, expected);
        std::vector<Complex> bins(real.bins());
        real.forward(signal, bins);
        float worst = 0.0f;
        for (uint32_t k = 0; k < real.bins(); ++k) {
            worst = std::fmax(worst, std::fabs(bins[k].re - expected[k].re));
            worst = std::fmax(worst, std::fabs(bins[k].im - expected[k].im));
        }
        KEEL_CHECK(worst < 2e-5f * static_cast<float>(n));
        std::vector<float> back(n);
        real.inverse(bins, back);
        float roundTrip = 0.0f;
        for (uint32_t i = 0; i < n; ++i) {
            roundTrip = std::fmax(roundTrip, std::fabs(back[i] - signal[i]));
        }
        KEEL_CHECK(roundTrip < 2e-6f * static_cast<float>(n));
    }
}

KEEL_TEST(dsp_fft_targets_agree_with_a_direct_dft) {
    // The transform through every compiled instruction-set target the machine supports, against
    // the double-precision DFT at a size with fused passes and a closing radix-2 stage.
    const NonRealtime nrt;
    constexpr uint32_t n = 2048;
    dsp::Fft fft(nrt, n);
    const std::vector<Complex> input = pseudoRandom(n, 2048);
    const std::vector<Complex> expected = naiveDft(input);
    for (const simd::Target target : {simd::Target::Baseline, simd::Target::Avx2}) {
        if (!simd::isTargetCompiled(target) || !simd::isTargetSupported(target)) {
            continue;
        }
        simd::overrideTarget(target);
        std::vector<Complex> output(n);
        fft.forward(input, output);
        float worst = 0.0f;
        for (uint32_t k = 0; k < n; ++k) {
            worst = std::fmax(worst, std::fabs(output[k].re - expected[k].re));
            worst = std::fmax(worst, std::fabs(output[k].im - expected[k].im));
        }
        KEEL_CHECK(worst < 1e-4f * static_cast<float>(n));
        std::vector<Complex> back(n);
        fft.inverse(output, back);
        float roundTrip = 0.0f;
        for (uint32_t i = 0; i < n; ++i) {
            roundTrip = std::fmax(roundTrip, std::fabs(back[i].re - input[i].re));
            roundTrip = std::fmax(roundTrip, std::fabs(back[i].im - input[i].im));
        }
        KEEL_CHECK(roundTrip < 1e-5f);
    }
    simd::clearTargetOverride();
}
