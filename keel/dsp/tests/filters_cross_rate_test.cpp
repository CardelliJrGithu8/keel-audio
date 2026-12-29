// The filters at 44.1, 48 and 96 kHz, each frequency checked in hertz against what its definition says the
// response is there - the cross-rate rule of docs/TESTING.md, which the DSP library's mutation runs asked for
// (OR-009 and OR-010, 2026-10-06): a frequency computed from a rate fixed at 48 kHz passes any test that only
// runs at 48 kHz. The biquad designers are read from their coefficients' transfer function; the one-pole and
// the state-variable filter, whose coefficients are not a transfer function, are measured with a sine.

#include <keel/dsp/filters.hpp>
#include <keel/dsp/voice_lanes.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstdio>
#include <numbers>

using namespace keel;

namespace {

constexpr double kRates[] = {44100.0, 48000.0, 96000.0};

/// The biquad's transfer function b(z) / a(z) at `hz`, in double from its float coefficients.
[[nodiscard]] std::complex<double> response(const dsp::BiquadCoefficients& c, double hz, double rate) {
    const double w = 2.0 * std::numbers::pi * hz / rate;
    const std::complex<double> z1 = std::polar(1.0, -w);
    const std::complex<double> z2 = z1 * z1;
    const std::complex<double> num = static_cast<double>(c.b0) + static_cast<double>(c.b1) * z1 + static_cast<double>(c.b2) * z2;
    const std::complex<double> den = 1.0 + static_cast<double>(c.a1) * z1 + static_cast<double>(c.a2) * z2;
    return num / den;
}

/// The amplitude of a unit sine at `hz` after `filter` (any callable float -> float), relative to the sine's:
/// one DFT bin over whole cycles after `settle` samples. The window is the smallest number of samples that
/// holds whole cycles at this rate, repeated to at least a tenth of a second.
template <class Filter>
[[nodiscard]] double gainAt(Filter&& filter, double hz, double rate, std::uint64_t settle) {
    std::uint64_t cycle = 0;
    for (std::uint64_t m = 1; m <= 1000 && cycle == 0; ++m) {
        const double samples = static_cast<double>(m) * rate / hz;
        if (std::fabs(samples - std::round(samples)) < 1e-9) {
            cycle = static_cast<std::uint64_t>(std::round(samples));
        }
    }
    if (cycle == 0) {
        return -1.0;
    }
    const std::uint64_t window = cycle * ((static_cast<std::uint64_t>(rate / 10.0) + cycle - 1) / cycle);
    const std::uint64_t start = (settle / cycle + 1) * cycle;
    double inRe = 0.0;
    double inIm = 0.0;
    double outRe = 0.0;
    double outIm = 0.0;
    for (std::uint64_t n = 0; n < start + window; ++n) {
        const double phase = 2.0 * std::numbers::pi * hz * static_cast<double>(n % cycle) / rate;
        const auto x = static_cast<float>(std::sin(phase));
        const float y = filter(x);
        if (n >= start) {
            inRe += static_cast<double>(x) * std::cos(phase);
            inIm += static_cast<double>(x) * std::sin(phase);
            outRe += static_cast<double>(y) * std::cos(phase);
            outIm += static_cast<double>(y) * std::sin(phase);
        }
    }
    return std::hypot(outRe, outIm) / std::hypot(inRe, inIm);
}

} // namespace

KEEL_TEST(dsp_biquad_designers_put_their_frequency_where_they_are_asked_at_every_rate) {
    // What each RBJ design is at its own frequency f0, exactly, by the cookbook's construction: a low- or
    // high-pass reads Q, the constant-peak band-pass 1, the notch 0, the all-pass -1 (half a turn), a peak
    // its gain and a shelf half its gain in decibels. Read at 300 Hz, 1 kHz and 6 kHz with Q 0.5, 0.7071 and
    // 3 - frequencies where single precision coefficients keep the response to well under 0.1 % - so a
    // design whose angle came from another rate misses by percent: 1 kHz designed at 48 kHz and run at 44.1
    // kHz has its corner at 919 Hz.
    std::uint32_t failures = 0;
    double worst = 0.0;
    for (const double rate : kRates) {
        for (const double hz : {300.0, 1000.0, 6000.0}) {
            for (const double q : {0.5, 0.7071, 3.0}) {
                const struct {
                    const char* name;
                    dsp::BiquadCoefficients c;
                    std::complex<double> expected;
                } designs[] = {
                    {"lowpass", dsp::BiquadCoefficients::lowpass(hz, q, rate), {q, 0.0}},
                    {"highpass", dsp::BiquadCoefficients::highpass(hz, q, rate), {q, 0.0}},
                    {"bandpass", dsp::BiquadCoefficients::bandpass(hz, q, rate), {1.0, 0.0}},
                    {"notch", dsp::BiquadCoefficients::notch(hz, q, rate), {0.0, 0.0}},
                    {"allpass", dsp::BiquadCoefficients::allpass(hz, q, rate), {-1.0, 0.0}},
                    {"peaking +9 dB", dsp::BiquadCoefficients::peaking(hz, q, rate, 9.0), {std::pow(10.0, 9.0 / 20.0), 0.0}},
                    {"low shelf -6 dB", dsp::BiquadCoefficients::lowShelf(hz, q, rate, -6.0), {std::pow(10.0, -6.0 / 40.0), 0.0}},
                    {"high shelf +12 dB", dsp::BiquadCoefficients::highShelf(hz, q, rate, 12.0), {std::pow(10.0, 12.0 / 40.0), 0.0}},
                };
                for (const auto& design : designs) {
                    const std::complex<double> h = response(design.c, hz, rate);
                    // By magnitude: the low- and high-pass (Q, at -90 and +90 degrees), the peak and the shelves.
                    // By value: the band-pass (1), the notch (0) and the all-pass (-1).
                    const bool magnitudeOnly = design.name[0] == 'l' || design.name[0] == 'h' || design.name[0] == 'p';
                    const double miss = magnitudeOnly ? std::fabs(std::abs(h) - std::abs(design.expected))
                                                      : std::abs(h - design.expected);
                    const double relative = miss / std::max(std::abs(design.expected), 1.0);
                    worst = std::max(worst, relative);
                    if (relative > 1e-3) {
                        ++failures;
                        std::printf("    %s at %.0f Hz, Q %.4f, %.0f Hz rate: H(f0) = %.6f%+.6fi, expected %.6f  <- FAILS\n",
                                    design.name, hz, q, rate, h.real(), h.imag(), design.expected.real());
                    }
                }
            }
        }
    }
    std::printf("    8 designs x 3 frequencies x 3 Q x 3 rates: worst miss at f0 %.2e of the expected response\n", worst);
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_filters_clamp_a_cutoff_at_the_same_fraction_of_every_rate) {
    // A cutoff above kMaxCutoffRatio of the rate lands on it (filters.hpp, clampCutoff): asked for 0.6 of the
    // rate, a low-pass is Q at exactly 0.49 of the rate, the one-pole's integrator gain is g / (1 + g) with
    // g = tan(0.49 pi), the DC blocker's pole is exp(-0.98 pi), and the state-variable filter is designed as it
    // would be there - 21 609 Hz at 44.1 kHz, 47 040 Hz at 96 kHz. Asked for less, a filter never reaches its
    // clamp: the DC blocker's limit fixed at 48 kHz survived every test until the clamp was asked for here.
    const double g = std::tan(std::numbers::pi * dsp::kMaxCutoffRatio);
    const double gainAtLimit = g / (1.0 + g);
    const double poleAtLimit = std::exp(-2.0 * std::numbers::pi * dsp::kMaxCutoffRatio);
    std::uint32_t failures = 0;
    for (const double rate : kRates) {
        const double limit = dsp::kMaxCutoffRatio * rate;
        const std::complex<double> h = response(dsp::BiquadCoefficients::lowpass(0.6 * rate, 0.7071, rate), limit, rate);
        const bool biquad = std::fabs(std::abs(h) - 0.7071) < 1e-3;
        dsp::OnePole onePole;
        onePole.set(static_cast<float>(0.6 * rate), rate);
        const bool onePoleOk = std::fabs(static_cast<double>(onePole.coefficient()) - gainAtLimit) <= 1e-6 * gainAtLimit;
        dsp::DcBlocker blocker;
        blocker.configure(static_cast<float>(0.6 * rate), rate);
        const bool blockerOk = std::fabs(static_cast<double>(blocker.pole()) - poleAtLimit) <= 1e-6 * poleAtLimit;
        const dsp::SvfCoefficients svfAbove = dsp::SvfCoefficients::make(0.6 * rate, 0.7071, rate);
        const dsp::SvfCoefficients svfAt = dsp::SvfCoefficients::make(limit, 0.7071, rate);
        const bool svf = svfAbove.a1 == svfAt.a1 && svfAbove.a2 == svfAt.a2 && svfAbove.a3 == svfAt.a3;
        const bool ok = biquad && onePoleOk && blockerOk && svf;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: a low-pass asked for %.0f Hz reads %.5f at %.0f Hz; one-pole gain %.7f (expected %.7f), DC "
                    "blocker pole %.7f (expected %.7f), SVF designed as there: %s%s\n",
                    rate, 0.6 * rate, std::abs(h), limit, static_cast<double>(onePole.coefficient()), gainAtLimit,
                    static_cast<double>(blocker.pole()), poleAtLimit, svf ? "yes" : "NO", ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_one_pole_and_svf_are_where_they_are_set_at_every_rate) {
    // Both are topology-preserving transforms, prewarped at their cutoff, so the digital response there is the
    // analog prototype's exactly: the one-pole low-pass 1/sqrt 2, the state-variable low-pass Q. Measured with a
    // sine at the cutoff, over whole cycles once settled. A lane of SvfLanes is designed as SvfCoefficients::make
    // designs it, bit for bit.
    std::uint32_t failures = 0;
    double worst = 0.0;
    for (const double rate : kRates) {
        const auto settle = static_cast<std::uint64_t>(rate / 10.0);
        for (const double hz : {300.0, 1000.0, 6000.0}) {
            dsp::OnePole onePole;
            onePole.set(static_cast<float>(hz), rate);
            const double one = gainAt([&onePole](float x) { return onePole.tick(x).lp; }, hz, rate, settle);
            const double missOne = std::fabs(one - 1.0 / std::numbers::sqrt2);
            worst = std::max(worst, missOne);
            failures += missOne <= 1e-3 ? 0u : 1u;
            if (missOne > 1e-3) {
                std::printf("    one-pole at %.0f Hz, %.0f Hz rate: |H| %.6f  <- FAILS\n", hz, rate, one);
            }
            for (const double q : {0.5, 0.7071, 3.0}) {
                dsp::Svf svf;
                svf.set(hz, q, rate);
                const double two = gainAt([&svf](float x) { return svf.tick(x).lp; }, hz, rate, settle);
                const double missTwo = std::fabs(two - q) / q;
                worst = std::max(worst, missTwo);
                failures += missTwo <= 1e-3 ? 0u : 1u;
                if (missTwo > 1e-3) {
                    std::printf("    SVF at %.0f Hz, Q %.4f, %.0f Hz rate: |H| %.6f  <- FAILS\n", hz, q, rate, two);
                }
                dsp::SvfLanes<8> lanes;
                lanes.set(5, hz, q, rate);
                const dsp::SvfCoefficients made = dsp::SvfCoefficients::make(hz, q, rate);
                const bool same = lanes.a1[5] == made.a1 && lanes.a2[5] == made.a2 && lanes.a3[5] == made.a3 && lanes.k[5] == made.k;
                failures += same ? 0u : 1u;
            }
        }
    }
    std::printf("    one-pole 1/sqrt 2 and SVF Q at the cutoff, 3 frequencies x 3 rates: worst relative miss %.2e\n", worst);
    KEEL_CHECK_EQ(failures, 0u);
}
