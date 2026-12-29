// The double-precision path, the 8x factor and the design report of dsp::BasicOversampler (KR-02 of the
// Electrical Abstractions work, 2026-12-10). The float path's bit-identity with the header before the
// template was checked outside the suite (MSVC and clang-cl, every float class, 2026-12-10); the
// suite's own float tests (halfband_test.cpp, the DSP conformance run) keep holding it.
#include <keel/dsp/halfband.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <utility>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;

namespace {

/// The full N-tap impulse response of a design: 1/2 at the centre, the side taps at odd offsets.
template <class Sample>
std::vector<double> fullTaps(const dsp::HalfBandDesign& design) {
    std::vector<double> h(design.taps, 0.0);
    const std::uint32_t c = design.centre();
    h[c] = 0.5;
    const Sample* side = design.sides<Sample>();
    for (std::uint32_t i = 0; i < design.sideTaps; ++i) {
        h[c - (2 * i + 1)] = static_cast<double>(side[i]);
        h[c + (2 * i + 1)] = static_cast<double>(side[i]);
    }
    return h;
}

/// Causal convolution y[n] = sum_j h[j] x[n - j], from a silent start.
std::vector<double> convolve(const std::vector<double>& h, const std::vector<double>& x) {
    std::vector<double> y(x.size(), 0.0);
    for (std::size_t n = 0; n < x.size(); ++n) {
        double acc = 0.0;
        for (std::size_t j = 0; j < h.size() && j <= n; ++j) {
            acc += h[j] * x[n - j];
        }
        y[n] = acc;
    }
    return y;
}

/// The cascade written as textbook filtering: stuff zeros and filter (gain 2) per stage on the way up,
/// delay by the padding, filter and keep every other sample per stage on the way down. The classes'
/// polyphase form is aligned so that up output n is (h * u)[n] times 2 and down output m is (h * v)[2m]
/// (derived in halfband.hpp's comments); this computes exactly that, in double, in another order.
std::vector<double> textbookRoundTrip(const std::vector<double>& h, const std::vector<double>& x, std::uint32_t stages,
                                      std::uint32_t pad) {
    std::vector<double> signal = x;
    for (std::uint32_t s = 0; s < stages; ++s) {
        std::vector<double> stuffed(signal.size() * 2, 0.0);
        for (std::size_t n = 0; n < signal.size(); ++n) {
            stuffed[2 * n] = signal[n];
        }
        signal = convolve(h, stuffed);
        for (double& v : signal) {
            v *= 2.0;
        }
    }
    if (stages > 0 && pad > 0) {
        std::vector<double> delayed(signal.size(), 0.0);
        for (std::size_t n = pad; n < signal.size(); ++n) {
            delayed[n] = signal[n - pad];
        }
        signal = delayed;
    }
    for (std::uint32_t s = 0; s < stages; ++s) {
        const std::vector<double> filtered = convolve(h, signal);
        signal.assign(filtered.size() / 2, 0.0);
        for (std::size_t m = 0; m < signal.size(); ++m) {
            signal[m] = filtered[2 * m];
        }
    }
    return signal;
}

/// A broadband test signal at about -6 dBFS: three tones and a deterministic noise.
double testSignal(std::uint64_t n) {
    std::uint64_t x = (n + 1) * 6364136223846793005ull;
    x ^= x >> 31;
    const double noise = static_cast<double>(x % 1000001) / 1000000.0 - 0.5;
    return 0.2 * std::sin(0.031 * static_cast<double>(n)) + 0.15 * std::sin(0.9 * static_cast<double>(n)) +
           0.1 * std::sin(2.6 * static_cast<double>(n)) + 0.1 * noise;
}

std::uint32_t stagesOf(std::uint32_t factor) { return factor == 8 ? 3u : (factor == 4 ? 2u : (factor == 2 ? 1u : 0u)); }

/// Runs `os` up and down (identity inside) over `x` in blocks of `block` on channel 0.
template <class Sample>
std::vector<double> roundTrip(dsp::BasicOversampler<Sample>& os, const std::vector<double>& x, std::uint32_t block) {
    std::vector<Sample> in(block), inner(static_cast<std::size_t>(block) * os.factor()), out(block);
    std::vector<double> result;
    for (std::size_t start = 0; start < x.size(); start += block) {
        const auto frames = static_cast<std::uint32_t>(x.size() - start < block ? x.size() - start : block);
        for (std::uint32_t f = 0; f < frames; ++f) {
            in[f] = static_cast<Sample>(x[start + f]);
        }
        os.up(0, in.data(), frames, inner.data());
        os.down(0, inner.data(), frames, out.data());
        for (std::uint32_t f = 0; f < frames; ++f) {
            result.push_back(static_cast<double>(out[f]));
        }
    }
    return result;
}

double worstDifference(const std::vector<double>& a, const std::vector<double>& b) {
    double worst = 0.0;
    for (std::size_t i = 0; i < a.size() && i < b.size(); ++i) {
        worst = std::fabs(a[i] - b[i]) > worst ? std::fabs(a[i] - b[i]) : worst;
    }
    return worst;
}

double dbfs(double value) { return value > 0.0 ? 20.0 * std::log10(value) : -std::numeric_limits<double>::infinity(); }

/// Amplitude of the component at `cycles` per sample, by projection onto a sine and a cosine over a
/// whole number of periods (`cycles * length` an integer, so the other tones are orthogonal to it).
double amplitudeAt(const std::vector<double>& y, std::size_t begin, std::size_t length, double cycles) {
    double s = 0.0;
    double c = 0.0;
    for (std::size_t i = 0; i < length; ++i) {
        const double phase = 2.0 * std::numbers::pi * cycles * static_cast<double>(begin + i);
        s += y[begin + i] * std::sin(phase);
        c += y[begin + i] * std::cos(phase);
    }
    return 2.0 * std::sqrt(s * s + c * c) / static_cast<double>(length);
}

} // namespace

KEEL_TEST(dsp_oversampler_double_path_computes_the_textbook_cascade_in_double) {
    // Both paths against the cascade computed as plain filtering, in double, from the taps each path
    // multiplies by. The double path must agree to rounding (1e-12 here, against signals near 0.5); the
    // float path's distance is its own arithmetic, the floor KR-02 put "near -140 dB relative to full
    // scale". Printed for both, at 2x, 4x and 8x, with and without padding.
    const NonRealtime nrt;
    // The double path's taps are the prototype's in double, not the float taps widened: both sides sum
    // to 1/2 to double rounding (the float taps miss by their own rounding), and they differ from the
    // float taps by up to the float rounding.
    for (const std::uint32_t taps : {31u, 63u, 127u}) {
        const dsp::HalfBandDesign design = dsp::HalfBandDesign::make(taps, 9.0);
        double exactSum = 0.0;
        double floatSum = 0.0;
        double widest = 0.0;
        for (std::uint32_t i = 0; i < design.sideTaps; ++i) {
            exactSum += 2.0 * design.sideExact[i];
            floatSum += 2.0 * static_cast<double>(design.side[i]);
            widest = std::fmax(widest, std::fabs(design.sideExact[i] - static_cast<double>(design.side[i])));
        }
        KEEL_CHECK(std::fabs(exactSum - 0.5) <= 1e-15);
        KEEL_CHECK(widest > 1e-12 && widest < 1e-7);
        std::printf("    %3u taps: double taps' sides sum to 1/2 %+.2e, float taps' %+.2e; largest difference %.2e\n", taps,
                    exactSum - 0.5, floatSum - 0.5, widest);
    }
    constexpr std::size_t kFrames = 2048;
    std::vector<double> x(kFrames);
    for (std::size_t n = 0; n < kFrames; ++n) {
        x[n] = testSignal(n);
    }
    for (const std::uint32_t factor : {2u, 4u, 8u}) {
        for (const std::uint32_t innerDelay : {0u, 3u}) {
            dsp::OversamplerDouble precise;
            precise.prepare(nrt, 1, factor, 256, 63, dsp::OversamplerDouble::kDefaultBeta, innerDelay);
            dsp::Oversampler single;
            single.prepare(nrt, 1, factor, 256, 63, dsp::Oversampler::kDefaultBeta, innerDelay);
            const std::vector<double> preciseOut = roundTrip(precise, x, 256);
            const std::vector<double> singleOut = roundTrip(single, x, 256);
            const std::vector<double> preciseRef =
                textbookRoundTrip(fullTaps<double>(precise.design()), x, stagesOf(factor), precise.padFrames());
            const std::vector<double> singleRef =
                textbookRoundTrip(fullTaps<float>(single.design()), x, stagesOf(factor), single.padFrames());
            const double preciseError = worstDifference(preciseOut, preciseRef);
            const double singleError = worstDifference(singleOut, singleRef);
            KEEL_CHECK(preciseError <= 1e-12);
            KEEL_CHECK(singleError <= 1e-5);
            KEEL_CHECK(preciseError < 1e-6 * singleError);
            std::printf("    %ux, padding %u: double path within %.3g (%.1f dBFS) of the textbook cascade, float path within "
                        "%.3g (%.1f dBFS)\n",
                        factor, precise.padFrames(), preciseError, dbfs(preciseError), singleError, dbfs(singleError));
        }
    }
}

KEEL_TEST(dsp_oversampler_eight_times_has_integer_latency_and_is_partition_independent) {
    const NonRealtime nrt;
    // 63 taps: (62 * (4 + 2 + 1) + pad 6) / 8 = 55. 31 taps: (30 * 7 + 6) / 8 = 27.
    for (const auto& [taps, expected] : {std::pair{63u, 55u}, std::pair{31u, 27u}}) {
        dsp::Oversampler single;
        single.prepare(nrt, 2, 8, 64, taps);
        dsp::OversamplerDouble precise;
        precise.prepare(nrt, 2, 8, 64, taps);
        KEEL_CHECK_EQ(single.factor(), 8u);
        KEEL_CHECK_EQ(single.latency(), expected);
        KEEL_CHECK_EQ(precise.latency(), expected);
        KEEL_CHECK_EQ(single.padFrames(), 6u);

        // An impulse comes back exactly latency() frames later, on both paths.
        std::vector<double> impulse(256, 0.0);
        impulse[5] = 1.0;
        const std::vector<double> back = roundTrip(single, impulse, 64);
        const std::vector<double> backPrecise = roundTrip(precise, impulse, 64);
        std::size_t peak = 0;
        std::size_t peakPrecise = 0;
        for (std::size_t i = 1; i < back.size(); ++i) {
            peak = std::fabs(back[i]) > std::fabs(back[peak]) ? i : peak;
            peakPrecise = std::fabs(backPrecise[i]) > std::fabs(backPrecise[peakPrecise]) ? i : peakPrecise;
        }
        KEEL_CHECK_EQ(peak, static_cast<std::size_t>(5 + expected));
        KEEL_CHECK_EQ(peakPrecise, static_cast<std::size_t>(5 + expected));
        KEEL_CHECK(back[peak] > 0.8);
    }

    // Partition independence on both paths: one block plan against a ragged one.
    std::vector<double> x(1000);
    for (std::size_t n = 0; n < x.size(); ++n) {
        x[n] = testSignal(n);
    }
    dsp::OversamplerDouble wholeOs;
    dsp::OversamplerDouble cutOs;
    wholeOs.prepare(nrt, 1, 8, 64);
    cutOs.prepare(nrt, 1, 8, 64);
    const std::vector<double> whole = roundTrip(wholeOs, x, 64);
    std::vector<double> pieces;
    {
        const std::uint32_t sizes[] = {1, 7, 13, 50, 64, 33};
        std::vector<double> in(64), inner(512), out(64);
        std::size_t offset = 0;
        std::size_t index = 0;
        while (offset < x.size()) {
            std::uint32_t n = sizes[index++ % 6];
            n = static_cast<std::uint32_t>(n > x.size() - offset ? x.size() - offset : n);
            for (std::uint32_t f = 0; f < n; ++f) {
                in[f] = x[offset + f];
            }
            cutOs.up(0, in.data(), n, inner.data());
            cutOs.down(0, inner.data(), n, out.data());
            pieces.insert(pieces.end(), out.begin(), out.begin() + n);
            offset += n;
        }
    }
    KEEL_CHECK(whole == pieces);

    std::vector<double> in(64, 0.1);
    std::vector<double> inner(512);
    std::vector<double> out(64);
    KEEL_CHECK_REALTIME_SAFE("double oversampler up and down at 8x", [&]() noexcept {
        wholeOs.up(0, in.data(), 64, inner.data());
        wholeOs.down(0, inner.data(), 64, out.data());
    });
}

KEEL_TEST(dsp_oversampler_report_matches_what_the_cascade_measurably_does) {
    // The report is computed from the taps; this checks it against the running cascade. Round-trip
    // gains of tones in the passband (double path, 8x) are measured by projection and compared with the
    // stages' gains; an upsampler's image of a tone near the band edge is measured against the gain at
    // its frequency and against the reported rejection. Then the table for 31, 63 and 127 taps.
    const NonRealtime nrt;
    constexpr std::size_t kLength = 4096;  // analysis window, outer frames; tones sit on whole cycles
    constexpr std::size_t kSettle = 512;
    dsp::OversamplerDouble os;
    os.prepare(nrt, 1, 8, 256);
    const dsp::OversamplerDouble::DesignReport report = os.report();
    KEEL_CHECK_EQ(report.passbandEdge, 0.4);
    KEEL_CHECK_EQ(report.latencyOuterFrames, os.latency());
    for (const std::size_t cycles : {205u, 819u, 1515u, 1638u}) { // 0.05, 0.2, 0.37 and 0.3999 fs
        const double f = static_cast<double>(cycles) / static_cast<double>(kLength);
        std::vector<double> x(kSettle + kLength + os.latency());
        for (std::size_t n = 0; n < x.size(); ++n) {
            x[n] = 0.5 * std::sin(2.0 * std::numbers::pi * f * static_cast<double>(n));
        }
        const std::vector<double> y = roundTrip(os, x, 256);
        const double measuredDb = 20.0 * std::log10(amplitudeAt(y, kSettle + os.latency(), kLength, f) / 0.5);
        double predictedDb = 0.0;
        for (std::uint32_t s = 0; s < 3; ++s) {
            predictedDb += 40.0 * std::log10(std::fabs(os.design().gain<double>(f / static_cast<double>(2u << s))));
        }
        const bool ok = std::fabs(measuredDb - predictedDb) <= 1e-6 && std::fabs(predictedDb) <= report.passbandRippleDb + 1e-9;
        KEEL_CHECK(ok);
        std::printf("    8x round trip at %.4f fs: measured %+.3e dB, stages' gains %+.3e dB, reported ripple %.3e dB%s\n", f,
                    measuredDb, predictedDb, report.passbandRippleDb, ok ? "" : "  <- FAILS");
        os.reset();
    }

    // An image: a tone at 0.39 of the input rate, up by one stage, leaves an image at 0.305 of the output
    // rate - inside the band the report rejects - beside the tone at 0.195.
    {
        dsp::BasicHalfBandUpsampler<double> up;
        up.prepare(nrt, 1, os.design());
        const std::size_t cycles = 1597; // 0.38989 of the input rate
        const double f0 = static_cast<double>(cycles) / static_cast<double>(kLength);
        std::vector<double> x(kSettle + kLength);
        for (std::size_t n = 0; n < x.size(); ++n) {
            x[n] = 0.5 * std::sin(2.0 * std::numbers::pi * f0 * static_cast<double>(n));
        }
        std::vector<double> y(2 * x.size());
        up.process(0, x.data(), static_cast<std::uint32_t>(x.size()), y.data());
        const double tone = amplitudeAt(y, 2 * kSettle, 2 * kLength, f0 / 2.0);
        const double image = amplitudeAt(y, 2 * kSettle, 2 * kLength, (1.0 - f0) / 2.0);
        const double measuredDb = 20.0 * std::log10(image / tone);
        const double predictedDb = 20.0 * std::log10(std::fabs(os.design().gain<double>((1.0 - f0) / 2.0)) /
                                                      std::fabs(os.design().gain<double>(f0 / 2.0)));
        const bool ok = std::fabs(measuredDb - predictedDb) <= 1e-4 && -measuredDb >= report.stopbandAttenuationDb - 1e-6;
        KEEL_CHECK(ok);
        std::printf("    image of a tone at %.4f of the input rate: measured %.4f dB below it, gains %.4f dB, reported "
                    "rejection %.4f dB%s\n",
                    f0, -measuredDb, -predictedDb, report.stopbandAttenuationDb, ok ? "" : "  <- FAILS");
    }

    // The table. 1x resamples nothing; every factor above it shares stage 0's rejection (the deeper
    // stages' bands lie inside it), and a longer design rejects more at the same window.
    for (const std::uint32_t taps : {31u, 63u, 127u}) {
        double attenuationAt2 = 0.0;
        for (const std::uint32_t factor : {1u, 2u, 4u, 8u}) {
            dsp::Oversampler single;
            single.prepare(nrt, 1, factor, 64, taps);
            dsp::OversamplerDouble precise;
            precise.prepare(nrt, 1, factor, 64, taps);
            const auto a = single.report();
            const auto b = precise.report();
            if (factor == 1) {
                KEEL_CHECK_EQ(a.passbandRippleDb, 0.0);
                KEEL_CHECK(std::isinf(a.stopbandAttenuationDb) && std::isinf(b.stopbandAttenuationDb));
            } else {
                attenuationAt2 = factor == 2 ? b.stopbandAttenuationDb : attenuationAt2;
                KEEL_CHECK_EQ(b.stopbandAttenuationDb, attenuationAt2);
                KEEL_CHECK(a.stopbandAttenuationDb > 20.0 && b.stopbandAttenuationDb > 20.0);
            }
            std::printf("    %3u taps, %ux: ripple %.3e dB (float taps %.3e), rejection %.2f dB (float taps %.2f), latency %u\n",
                        taps, factor, b.passbandRippleDb, a.passbandRippleDb, b.stopbandAttenuationDb,
                        a.stopbandAttenuationDb, b.latencyOuterFrames);
        }
    }
    dsp::Oversampler shortOs;
    dsp::Oversampler longOs;
    shortOs.prepare(nrt, 1, 2, 64, 31);
    longOs.prepare(nrt, 1, 2, 64, 127);
    KEEL_CHECK(longOs.report().stopbandAttenuationDb > os.report().stopbandAttenuationDb);
    KEEL_CHECK(os.report().stopbandAttenuationDb > shortOs.report().stopbandAttenuationDb);
    // An edge outside (0, 0.5) is clamped, not trusted.
    KEEL_CHECK_EQ(os.report(0.7).passbandEdge, 0.49);
    KEEL_CHECK_EQ(os.report(-1.0).passbandEdge, 0.01);
}
