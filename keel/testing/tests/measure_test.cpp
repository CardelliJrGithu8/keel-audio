// The measurement kit (the DSP roadmap's E1, docs/TESTING.md "Measurement kit"): each instrument against values
// known by construction, and each with a fault it must catch. The numbers the roadmap asks the kit to reproduce on
// Keel's own units are in keel/dsp/tests/measure_reference_test.cpp.

#include <keel/testing/measure/aliasmap.hpp>
#include <keel/testing/measure/crossrate.hpp>
#include <keel/testing/measure/fft.hpp>
#include <keel/testing/measure/harmonics.hpp>
#include <keel/testing/measure/null.hpp>
#include <keel/testing/measure/sidebands.hpp>
#include <keel/testing/measure/windows.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <numbers>
#include <utility>
#include <vector>

using namespace keel::testing::measure;

namespace {

constexpr double kRate = 48000.0;
constexpr double kTwoPi = 2.0 * std::numbers::pi;

/// A deterministic value in [-1, 1) for index i (no RNG: the kit's tests must not depend on keel/dsp).
[[nodiscard]] double scramble(std::uint64_t i) {
    std::uint64_t x = (i + 1) * 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    x ^= x >> 31;
    return static_cast<double>(x >> 11) * 0x1p-52 - 1.0;
}

/// A sum of sines, each (bin, amplitude) on an n-point grid.
[[nodiscard]] std::vector<float> tones(std::size_t n, std::initializer_list<std::pair<double, double>> parts) {
    std::vector<float> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        double sum = 0.0;
        for (const auto& [bin, amplitude] : parts) {
            sum += amplitude * std::sin(kTwoPi * bin * static_cast<double>(i) / static_cast<double>(n));
        }
        out[i] = static_cast<float>(sum);
    }
    return out;
}

} // namespace

KEEL_TEST(testing_measure_fft_is_the_dft) {
    constexpr std::size_t n = 64;
    std::vector<std::complex<double>> data(n);
    for (std::size_t i = 0; i < n; ++i) {
        data[i] = {scramble(i), scramble(1000 + i)};
    }
    const std::vector<std::complex<double>> input = data;
    KEEL_REQUIRE(fft(data));
    double worst = 0.0;
    double timeEnergy = 0.0;
    double frequencyEnergy = 0.0;
    for (std::size_t k = 0; k < n; ++k) {
        std::complex<double> direct{};
        for (std::size_t i = 0; i < n; ++i) {
            const double angle = -kTwoPi * static_cast<double>(k * i) / static_cast<double>(n);
            direct += input[i] * std::complex<double>(std::cos(angle), std::sin(angle));
        }
        worst = std::fmax(worst, std::abs(direct - data[k]));
        timeEnergy += std::norm(input[k]);
        frequencyEnergy += std::norm(data[k]);
    }
    std::printf("    64-point FFT against the direct DFT: worst difference %.3g; Parseval %.15f\n", worst,
                frequencyEnergy / (static_cast<double>(n) * timeEnergy));
    KEEL_CHECK(worst < 1e-12);
    KEEL_CHECK_NEAR(frequencyEnergy / (static_cast<double>(n) * timeEnergy), 1.0, 1e-12);
    std::vector<std::complex<double>> odd(48);
    KEEL_CHECK_FALSE(fft(odd)); // not a power of two: refused, untouched
    KEEL_CHECK_EQ(oddBinNear(kRate, 4096, 8004.0), std::size_t{683});
    KEEL_CHECK_EQ(oddBinNear(kRate, 16384, 1000.0), std::size_t{341});
}

// A tone with a second harmonic 40 dB down and an inharmonic tone 60 dB down, on an odd bin of 2^14: the meter must
// give each back where it was put. A float render's rounding sits near -150 dB, far below both.
KEEL_TEST(testing_measure_harmonics_gives_back_what_was_put_in) {
    constexpr std::size_t n = 16384;
    const std::size_t k = oddBinNear(kRate, n, 1000.0);
    const double inharmonicBin = static_cast<double>(3 * k + 7);
    const std::vector<float> signal = tones(n, {{static_cast<double>(k), 0.5},
                                                {static_cast<double>(2 * k), 0.005},
                                                {inharmonicBin, 0.0005}});
    const HarmonicReport report = harmonics(signal, k, kRate);
    std::printf("    on bin %zu: fundamental %.3f dB, harmonics %.3f dB, inharmonic %.3f dB, worst %.3f dB at %.1f Hz\n",
                k, report.fundamentalDb, report.harmonicsDb, report.inharmonicDb, report.worstInharmonicDb,
                report.worstInharmonicHz);
    KEEL_REQUIRE(report.valid);
    KEEL_CHECK_NEAR(report.fundamentalDb, 20.0 * std::log10(0.5), 0.001);
    KEEL_CHECK_NEAR(report.harmonicsDb, -40.0, 0.01);
    KEEL_CHECK_NEAR(report.inharmonicDb, -60.0, 0.01);
    KEEL_CHECK_NEAR(report.worstInharmonicDb, -60.0, 0.01);
    KEEL_CHECK_NEAR(report.worstInharmonicHz, binFrequency(kRate, n, 3 * k + 7), 1e-9);

    // The fault the meter exists for: a sine clipped hard, with nothing to band-limit the corners, aliases.
    std::vector<float> clipped = tones(n, {{static_cast<double>(k), 1.0}});
    for (float& sample : clipped) {
        sample = std::fmax(-0.5f, std::fmin(0.5f, sample));
    }
    const HarmonicReport fault = harmonics(clipped, k, kRate);
    std::printf("    the same tone hard-clipped at 0.5: harmonics %.1f dB, inharmonic %.1f dB, worst %.1f dB at %.0f Hz\n",
                fault.harmonicsDb, fault.inharmonicDb, fault.worstInharmonicDb, fault.worstInharmonicHz);
    KEEL_CHECK(fault.inharmonicDb > report.inharmonicDb + 10.0);
    KEEL_CHECK(fault.harmonicsDb > -20.0);
    KEEL_CHECK_FALSE(harmonics(std::vector<float>(1000), 3, kRate).valid); // not a power of two
}

// A band-limited render delayed by 3.25 samples: the null finds the delay and leaves almost nothing; a one-sample
// glitch of 1e-3 in it is the residual's peak, and the twin gap names it before any alignment.
KEEL_TEST(testing_measure_null_aligns_a_twin_and_shows_what_differs) {
    constexpr std::size_t n = 4096;
    const auto band = [](double t) {
        return 0.4 * std::sin(kTwoPi * 440.0 * t / kRate) + 0.2 * std::sin(kTwoPi * 1210.0 * t / kRate + 0.3);
    };
    std::vector<float> twin(n);
    std::vector<float> render(n);
    for (std::size_t i = 0; i < n; ++i) {
        twin[i] = static_cast<float>(band(static_cast<double>(i)));
        render[i] = static_cast<float>(band(static_cast<double>(i) - 3.25));
    }
    const Region region{512, n - 512};
    const NullReport integer = nullTest(render, twin, region, NullOptions{8, false});
    const NullReport aligned = nullTest(render, twin, region, NullOptions{8, true});
    std::printf("    integer search: lag %lld, residual %.1f dB; with the fraction: lag %lld + %.4f, residual %.1f dB\n",
                static_cast<long long>(integer.lag), integer.rmsResidualDb, static_cast<long long>(aligned.lag),
                aligned.fraction, aligned.rmsResidualDb);
    KEEL_REQUIRE(aligned.valid);
    KEEL_CHECK_EQ(integer.lag, std::int64_t{3});
    KEEL_CHECK_NEAR(static_cast<double>(aligned.lag) + aligned.fraction, 3.25, 0.002);
    KEEL_CHECK(aligned.rmsResidualDb < -80.0);
    KEEL_CHECK(aligned.rmsResidualDb < integer.rmsResidualDb - 20.0);

    std::vector<float> glitched = twin;
    glitched[2000] += 1e-3f;
    const NullReport glitch = nullTest(glitched, twin, region);
    std::printf("    a 1e-3 glitch: peak residual %.6f (%.1f dBFS); twin gap %.6f\n", glitch.peakResidual,
                glitch.peakResidualDbfs, twinGap(glitched, twin, region));
    KEEL_CHECK_NEAR(glitch.peakResidual, 1e-3, 1e-7);
    KEEL_CHECK_NEAR(twinGap(glitched, twin, region), 1e-3, 1e-7);
    // OR-001's F3: a "twin" that is the render itself nulls to nothing, whatever the render holds.
    KEEL_CHECK_EQ(nullTest(glitched, glitched, region).peakResidual, 0.0);
    KEEL_CHECK_FALSE(nullTest(render, twin, Region{0, n + 1}).valid);
}

// A 1 kHz tone whose gain rises from 0.5 to 1 over 100 ms, the gain read per frame and read once per 32-frame block:
// the staircase's images at k * fs / 32 are what the meter is for, and the smooth ramp has none. The threshold is
// calibrated on fault-free renders at other phases and scored on this one, as OR-001 does it.
KEEL_TEST(testing_measure_sidebands_see_a_control_read_once_per_block) {
    constexpr std::size_t n = 9600;
    const Region region{2400, 7200};
    const auto render = [&](bool staircase, double phase) {
        std::vector<float> out(n);
        for (std::size_t i = 0; i < n; ++i) {
            const std::size_t at = staircase ? i - i % 32 : i;
            const double ramp = std::fmin(1.0, std::fmax(0.0, (static_cast<double>(at) - 2400.0) / 4800.0));
            const double gain = 0.5 + 0.5 * ramp;
            out[i] = static_cast<float>(gain * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / kRate + phase));
        }
        return out;
    };
    const DeclaredPartial partial{0, n, 1000.0, {}, {1}};
    SidebandOptions options;
    options.sampleRate = kRate;
    options.periodFrames = 32.0;
    std::vector<double> calibration;
    for (int seed = 0; seed < 8; ++seed) {
        const std::vector<float> faultFree = render(false, 0.37 * static_cast<double>(seed));
        calibration.push_back(sidebands(faultFree, region, {&partial, 1}, options).worstRatioDb);
    }
    const double threshold = calibratedThresholdDb(calibration);
    const SidebandReport smooth = sidebands(render(false, 5.0), region, {&partial, 1}, options);
    const SidebandReport stepped = sidebands(render(true, 5.0), region, {&partial, 1}, options);
    std::printf("    %zu windows; per frame %.1f dB, once per block %.1f dB; threshold %.1f dB from 8 calibration phases\n",
                stepped.windows, smooth.worstRatioDb, stepped.worstRatioDb, threshold);
    KEEL_REQUIRE(stepped.applicable);
    KEEL_CHECK(smooth.worstRatioDb < threshold);
    KEEL_CHECK(stepped.worstRatioDb > threshold + 20.0);

    // Nothing declared, nothing to measure: OR-001's D2 is blind on material without partials, and says so.
    const SidebandReport none = sidebands(render(true, 5.0), region, {}, options);
    KEEL_CHECK_FALSE(none.applicable);
}

// The DFT of a length that is not a power of two, its inverse, and a sine resampled from 44.1 to 48 kHz against the
// sine computed at 48 kHz.
KEEL_TEST(testing_measure_dft_of_any_length_resamples_a_periodic_render) {
    constexpr std::size_t n = 48;
    std::vector<std::complex<double>> input(n);
    for (std::size_t i = 0; i < n; ++i) {
        input[i] = {scramble(2000 + i), scramble(3000 + i)};
    }
    const std::vector<std::complex<double>> spectrum = dft(input);
    const std::vector<std::complex<double>> back = inverseDft(spectrum);
    double worst = 0.0;
    double roundTrip = 0.0;
    for (std::size_t k = 0; k < n; ++k) {
        std::complex<double> direct{};
        for (std::size_t i = 0; i < n; ++i) {
            const double angle = -kTwoPi * static_cast<double>(k * i) / static_cast<double>(n);
            direct += input[i] * std::complex<double>(std::cos(angle), std::sin(angle));
        }
        worst = std::fmax(worst, std::abs(direct - spectrum[k]));
        roundTrip = std::fmax(roundTrip, std::abs(back[k] - input[k]));
    }
    std::vector<float> sine(4410); // 100 cycles of 1 kHz at 44.1 kHz: periodic over the render
    for (std::size_t i = 0; i < sine.size(); ++i) {
        sine[i] = static_cast<float>(0.5 * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / 44100.0));
    }
    const std::vector<double> resampled = resampleByDft(sine, 44100.0, kRate);
    double resampleError = 0.0;
    for (std::size_t i = 0; i < resampled.size(); ++i) {
        const double exact = 0.5 * std::sin(kTwoPi * 1000.0 * static_cast<double>(i) / kRate);
        resampleError = std::fmax(resampleError, std::fabs(resampled[i] - exact));
    }
    std::printf("    48-point DFT against the direct one: %.3g; round trip %.3g; 1 kHz from 44.1 to 48 kHz: %zu samples, "
                "worst error %.3g\n",
                worst, roundTrip, resampled.size(), resampleError);
    KEEL_CHECK(worst < 1e-10);
    KEEL_CHECK(roundTrip < 1e-12);
    KEEL_CHECK_EQ(resampled.size(), std::size_t{4800});
    KEEL_CHECK(resampleError < 1e-6);
}

// The same four tones through a one-pole low-pass at 44.1, 48, 96 and 192 kHz. Its coefficient computed from its
// cutoff in Hz gives the same third-octave levels at every rate; computed once for 48 kHz and kept - a constant fixed
// in samples - it moves the cutoff with the rate, which no render on its own shows and the cross-rate mode must.
KEEL_TEST(testing_measure_cross_rate_catches_a_constant_fixed_in_samples) {
    const std::vector<double> rates{44100.0, 48000.0, 96000.0, 192000.0};
    const auto render = [](double rate, bool fixedInSamples) {
        const double cutoff = 1000.0;
        const double a = std::exp(-kTwoPi * cutoff / (fixedInSamples ? 48000.0 : rate));
        const auto frames = static_cast<std::size_t>(rate); // one second; the last half is kept, settled and periodic
        std::vector<float> out;
        out.reserve(frames / 2);
        double state = 0.0;
        for (std::size_t i = 0; i < frames; ++i) {
            double x = 0.0;
            for (const double hz : {100.0, 316.0, 1000.0, 3162.0}) { // every one periodic over half a second
                x += 0.2 * std::sin(kTwoPi * hz * static_cast<double>(i) / rate);
            }
            state = (1.0 - a) * x + a * state;
            if (i >= frames / 2) {
                out.push_back(static_cast<float>(state));
            }
        }
        return out;
    };
    std::vector<std::vector<float>> correct;
    std::vector<std::vector<float>> fault;
    for (const double rate : rates) {
        correct.push_back(render(rate, false));
        fault.push_back(render(rate, true));
    }
    const CrossRateReport good = crossRate(correct, rates, 1);
    const CrossRateReport bad = crossRate(fault, rates, 1);
    for (std::size_t r = 0; r < rates.size(); ++r) {
        std::printf("    %6.1f kHz: from the cutoff in Hz %.3f dB at %.0f Hz; fixed for 48 kHz %.3f dB at %.0f Hz\n",
                    rates[r] / 1000.0, good.worstDifferenceDb[r], good.worstBandHz[r], bad.worstDifferenceDb[r],
                    bad.worstBandHz[r]);
    }
    KEEL_REQUIRE_EQ(good.worstDifferenceDb.size(), rates.size());
    KEEL_CHECK(good.worstDb < 0.5);
    KEEL_CHECK(bad.worstDb > 3.0);
    KEEL_CHECK_EQ(bad.worstDifferenceDb[1], 0.0); // the reference against itself
}

// A sine clipped hard at half its peak, nothing band-limiting the corners: at the base rate its harmonics above the
// Nyquist fold back as aliases, which the same clip rendered at 8x and cut to the base band does not have. A plain
// gain makes no harmonics, so it has nothing to fold.
KEEL_TEST(testing_measure_alias_map_finds_what_the_base_rate_adds) {
    const auto clip = [](double rate, std::size_t frames, std::size_t bin) {
        static_cast<void>(rate);
        std::vector<float> out(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            const double phase = static_cast<double>(bin) * static_cast<double>(i) / static_cast<double>(frames);
            out[i] = static_cast<float>(std::fmax(-0.5, std::fmin(0.5, std::sin(kTwoPi * phase))));
        }
        return out;
    };
    const auto gain = [](double rate, std::size_t frames, std::size_t bin) {
        static_cast<void>(rate);
        std::vector<float> out(frames);
        for (std::size_t i = 0; i < frames; ++i) {
            out[i] = static_cast<float>(0.5 * std::sin(kTwoPi * static_cast<double>(bin) * static_cast<double>(i) /
                                                       static_cast<double>(frames)));
        }
        return out;
    };
    const std::vector<double> tones{250.0, 1000.0, 4000.0, 10000.0};
    const std::vector<AliasMapPoint> clipped = aliasMap(clip, kRate, 4096, tones);
    const std::vector<AliasMapPoint> plain = aliasMap(gain, kRate, 4096, tones);
    KEEL_REQUIRE_EQ(clipped.size(), tones.size());
    KEEL_REQUIRE_EQ(plain.size(), tones.size());
    for (std::size_t t = 0; t < tones.size(); ++t) {
        std::printf("    %7.1f Hz: the clip's base %.1f dB, its 8x reference %.1f dB, alias %.1f dB; the gain's %.1f dB\n",
                    clipped[t].hz, clipped[t].baseInharmonicDb, clipped[t].referenceInharmonicDb, clipped[t].aliasDb,
                    plain[t].aliasDb);
        KEEL_CHECK(plain[t].aliasDb < -120.0);
    }
    KEEL_CHECK(clipped.back().aliasDb > -40.0);
    KEEL_CHECK(clipped.back().referenceInharmonicDb < clipped.back().baseInharmonicDb - 10.0);
    KEEL_CHECK(aliasMap(clip, kRate, 4000, tones).empty()); // not a power of two
}
