// The resampling quality suite (ROADMAP M13): for the 2x and 4x cascades at 31, 63 and 127 taps,
// the passband droop up to 0.4 fs, the image rejection of the upsampler, the alias rejection of
// the downsampler and the round-trip latency, printed as a table (docs/DSP_DESIGN.md §7 records
// it) and bounded for the default design.

#include <keel/dsp/fft.hpp>
#include <keel/dsp/halfband.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;

namespace {

constexpr std::uint32_t kN = 8192; // outer frames per measurement

/// Hann-windowed magnitude spectrum of `signal` (a power-of-two length), linear.
std::vector<float> spectrum(const NonRealtime& nrt, const std::vector<float>& signal) {
    const std::uint32_t n = static_cast<std::uint32_t>(signal.size());
    std::vector<float> windowed(n);
    for (std::uint32_t i = 0; i < n; ++i) {
        const double w = 0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * static_cast<double>(i) / n);
        windowed[i] = signal[i] * static_cast<float>(w);
    }
    dsp::RealFft fft(nrt, n);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(windowed, bins);
    std::vector<float> magnitude(bins.size());
    for (std::size_t k = 0; k < bins.size(); ++k) {
        magnitude[k] = std::sqrt(bins[k].magnitudeSquared());
    }
    return magnitude;
}

/// The energy around a bin (the Hann main lobe: bin +- 2), as a magnitude.
float around(const std::vector<float>& magnitude, std::int64_t bin) {
    double sum = 0.0;
    for (std::int64_t k = bin - 2; k <= bin + 2; ++k) {
        if (k >= 0 && k < static_cast<std::int64_t>(magnitude.size())) {
            sum += static_cast<double>(magnitude[static_cast<std::size_t>(k)]) * static_cast<double>(magnitude[static_cast<std::size_t>(k)]);
        }
    }
    return static_cast<float>(std::sqrt(sum));
}

float db(float ratio) {
    return 20.0f * std::log10(ratio > 1e-12f ? ratio : 1e-12f);
}

std::vector<float> sine(std::uint32_t frames, double cycles) {
    std::vector<float> s(frames);
    for (std::uint32_t i = 0; i < frames; ++i) {
        s[i] = 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * cycles * static_cast<double>(i) / frames));
    }
    return s;
}

struct Quality {
    float worstDroopDb = 0.0f;      ///< passband gain deviation up to 0.4 fs, relative to 0.05 fs
    float minImageDb = 1000.0f;     ///< upsampler image rejection over the passband tones
    float minAliasDb = 1000.0f;     ///< downsampler alias rejection for tones at 0.65..0.9 fs (the stopband)
    float transitionAliasDb = 0.0f; ///< the same for a tone at 0.55 fs, inside the transition band
    std::uint32_t latency = 0;
};

Quality measure(const NonRealtime& nrt, std::uint32_t factor, std::uint32_t taps) {
    Quality q;
    dsp::Oversampler os;
    os.prepare(nrt, 1, factor, kN, taps, dsp::Oversampler::kDefaultBeta);
    q.latency = os.latency();
    const std::uint32_t inner = kN * factor;
    // Passband and images: outer tones at 0.05..0.4 fs, upsampled.
    float reference = 0.0f;
    for (const double fraction : {0.05, 0.1, 0.2, 0.3, 0.4}) {
        const double cycles = std::round(fraction * kN);
        const std::vector<float> tone = sine(kN, cycles);
        std::vector<float> up(inner, 0.0f);
        os.reset();
        os.up(0, tone.data(), kN, up.data());
        const std::vector<float> magnitude = spectrum(nrt, up);
        const float level = around(magnitude, static_cast<std::int64_t>(cycles));
        if (fraction == 0.05) {
            reference = level;
        } else {
            q.worstDroopDb = std::fmax(q.worstDroopDb, std::fabs(db(level / reference)));
        }
        for (std::uint32_t k = 1; k < factor; ++k) {
            for (const std::int64_t image : {static_cast<std::int64_t>(k * kN) - static_cast<std::int64_t>(cycles),
                                             static_cast<std::int64_t>(k * kN) + static_cast<std::int64_t>(cycles)}) {
                if (image > 0 && image < static_cast<std::int64_t>(inner / 2)) {
                    q.minImageDb = std::fmin(q.minImageDb, db(level / around(magnitude, image)));
                }
            }
        }
    }
    // Aliases: inner tones above the outer Nyquist, downsampled; the alias lands at (1 - g) fs.
    // A half-band filter's transition band straddles 0.5 fs, so 0.55 fs is measured on its own
    // (the don't-care region) and the stopband figure runs from 0.65 fs.
    for (const double g : {0.55, 0.65, 0.7, 0.8, 0.9}) {
        const double cycles = std::round(g * kN); // cycles per kN outer frames == per `inner` inner frames
        std::vector<float> tone = sine(inner, cycles);
        std::vector<float> down(kN, 0.0f);
        os.reset();
        os.down(0, tone.data(), kN, down.data());
        const std::vector<float> magnitude = spectrum(nrt, down);
        const std::int64_t aliasBin = static_cast<std::int64_t>(std::round((1.0 - g) * kN));
        // The inner tone's own level through the same window, for the ratio.
        const float toneLevel = around(spectrum(nrt, sine(kN, static_cast<double>(aliasBin))), aliasBin);
        const float rejection = db(toneLevel / around(magnitude, aliasBin));
        if (g == 0.55) {
            q.transitionAliasDb = rejection;
        } else {
            q.minAliasDb = std::fmin(q.minAliasDb, rejection);
        }
    }
    return q;
}

} // namespace

KEEL_TEST(dsp_resampling_quality_table) {
    const NonRealtime nrt;
    std::printf("resampling quality (Kaiser beta %.0f, %u outer frames):\n", dsp::Oversampler::kDefaultBeta, kN);
    std::printf("  factor taps  droop<=0.4fs  images    aliases>=0.65fs  alias@0.55fs  latency\n");
    Quality defaults2{};
    Quality defaults4{};
    for (const std::uint32_t factor : {2u, 4u}) {
        for (const std::uint32_t taps : {31u, 63u, 127u}) {
            const Quality q = measure(nrt, factor, taps);
            std::printf("  %ux     %3u   %7.4f dB   %6.1f dB   %6.1f dB       %6.1f dB     %u frames\n", factor, taps,
                        static_cast<double>(q.worstDroopDb), static_cast<double>(q.minImageDb), static_cast<double>(q.minAliasDb),
                        static_cast<double>(q.transitionAliasDb), q.latency);
            if (taps == 63) {
                (factor == 2 ? defaults2 : defaults4) = q;
            }
            KEEL_CHECK(q.minImageDb > 20.0f);
            KEEL_CHECK(q.minAliasDb > 20.0f);
            KEEL_CHECK(q.latency > 0u);
        }
    }
    // The default design (63 taps): the figures docs/DSP_DESIGN.md §7 records, with margin.
    KEEL_CHECK(defaults2.worstDroopDb < 0.02f);
    KEEL_CHECK(defaults2.minImageDb > 85.0f);
    KEEL_CHECK(defaults2.minAliasDb > 75.0f);
    KEEL_CHECK(defaults4.worstDroopDb < 0.02f);
    KEEL_CHECK(defaults4.minImageDb > 85.0f);
    KEEL_CHECK(defaults4.minAliasDb > 75.0f);
    KEEL_CHECK_EQ(defaults2.latency, 31u);
}
