// Half-band resampling: the design's DC gain, the interpolator's image rejection and passband
// droop, the decimator's alias rejection, exact round-trip latency, the 4x cascade's integer
// latency, block-partition independence and realtime safety.

#include <keel/dsp/fft.hpp>
#include <keel/dsp/halfband.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <keel/base/assert.hpp>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;
using keel::dsp::HalfBandDesign;
using keel::dsp::HalfBandDownsampler;
using keel::dsp::HalfBandUpsampler;
using keel::dsp::Oversampler;

namespace {

constexpr std::uint32_t kN = 8192; // analysis length at the higher rate

float decibels(float magnitude) { return dsp::magnitudeToDecibels(magnitude); }

/// Magnitude per bin of `signal` (kN samples), normalised so a full-scale sine reads 1.
std::vector<float> spectrum(const NonRealtime& nrt, const std::vector<float>& signal) {
    dsp::RealFft fft(nrt, kN);
    std::vector<dsp::Complex> bins(fft.bins());
    fft.forward(signal, bins);
    std::vector<float> magnitude(bins.size());
    for (std::size_t k = 0; k < bins.size(); ++k) {
        magnitude[k] = 2.0f * std::sqrt(bins[k].magnitudeSquared()) / static_cast<float>(kN);
    }
    return magnitude;
}

/// A sine with `cycles` periods over `length` samples (an exact analysis bin).
std::vector<float> tone(std::uint32_t cycles, std::uint32_t length) {
    std::vector<float> out(length);
    for (std::uint32_t i = 0; i < length; ++i) {
        out[i] = static_cast<float>(std::sin(2.0 * std::numbers::pi * cycles * i / static_cast<double>(length)));
    }
    return out;
}

std::atomic<int> gPreconditions{0};

void countPrecondition(const char*, const char*, const char*, int) noexcept KEEL_RT {
    gPreconditions.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

// A call outside the oversampler's configuration touches nothing: a block longer than prepare() was given,
// or a channel past channels(), ran past the stage buffers until 2026-10-03 (the DSP library's review of
// that day; no caller reached it). A checked build fails the precondition; every build returns at once.
KEEL_TEST(dsp_oversampler_outside_its_configuration_touches_nothing) {
    const NonRealtime nrt;
    Oversampler os;
    os.prepare(nrt, 2, 4, 64);
    std::vector<float> in(4 * 65, 0.5f);
    std::vector<float> out(4 * 65, -7.0f);
    gPreconditions.store(0);
    base::setAssertHandler(&countPrecondition);
    os.up(0, in.data(), 65, out.data()); // one frame more than it was prepared for
    os.up(2, in.data(), 16, out.data()); // a channel it does not have
    os.down(0, in.data(), 65, out.data());
    os.down(2, in.data(), 16, out.data());
    base::setAssertHandler(nullptr);
    bool untouched = true;
    for (std::size_t i = 0; i < out.size(); ++i) {
        untouched = untouched && out[i] == -7.0f && in[i] == 0.5f; // down() would have delayed `in` in place
    }
    KEEL_CHECK(untouched);
    KEEL_CHECK_EQ(gPreconditions.load(), KEEL_CHECKS_ENABLED ? 4 : 0);
    os.up(1, in.data(), 64, out.data()); // inside its configuration it works as before
    KEEL_CHECK(out[0] != -7.0f);
}

KEEL_TEST(dsp_halfband_design_has_unit_dc_gain_and_the_half_band_shape) {
    const HalfBandDesign d = HalfBandDesign::make(63, 9.0);
    KEEL_CHECK_EQ(d.taps, 63u);
    KEEL_CHECK_EQ(d.sideTaps, 16u);
    KEEL_CHECK_EQ(d.centre(), 31u);
    double sum = 0.0;
    for (std::uint32_t i = 0; i < d.sideTaps; ++i) {
        sum += static_cast<double>(d.side[i]);
    }
    KEEL_CHECK_NEAR(sum, 0.25, 1e-6);
    KEEL_CHECK(d.side[0] > 0.3f && d.side[0] < 0.32f);  // 1/pi times the window, near the centre
    KEEL_CHECK(std::fabs(d.side[15]) < 1e-3f);           // the window has tapered the outermost tap
    KEEL_CHECK_EQ(HalfBandDesign::make(1, 9.0).taps, 7u);  // clamped low
    KEEL_CHECK_EQ(HalfBandDesign::make(500, 9.0).taps, 127u); // clamped high
    KEEL_CHECK_EQ(HalfBandDesign::make(48, 9.0).taps, 47u);  // rounded to 4k - 1

    // A constant passes both directions with gain 1 once the histories are full.
    const NonRealtime nrt;
    HalfBandUpsampler up;
    up.prepare(nrt, 1, d);
    std::vector<float> in(256, 0.75f);
    std::vector<float> high(512);
    up.process(0, in.data(), 256, high.data());
    KEEL_CHECK_NEAR(high[400], 0.75f, 1e-6f);
    KEEL_CHECK_NEAR(high[401], 0.75f, 1e-6f);
    HalfBandDownsampler down;
    down.prepare(nrt, 1, d);
    std::vector<float> low(256);
    down.process(0, high.data(), 256, low.data());
    KEEL_CHECK_NEAR(low[200], 0.75f, 1e-6f);
}

KEEL_TEST(dsp_halfband_upsampler_rejects_images_and_keeps_the_passband) {
    const NonRealtime nrt;
    const HalfBandDesign d = HalfBandDesign::make(Oversampler::kDefaultTaps, Oversampler::kDefaultBeta);
    // Tones at f = cycles / (kN / 2) of the low rate; after upsampling they sit at bin `cycles`
    // of a kN-point analysis at the high rate, their images at kN / 2 - cycles.
    struct Probe {
        std::uint32_t cycles; // of kN / 2 low-rate samples
        float maxDroopDb;
        float minImageDb;
    };
    // Bounds hold 10 dB / an order of magnitude of margin under the 2026-09-04 measurements
    // (63 taps, beta 9: droop below 0.001 dB to 0.40 fs, images 94 to 116 dB down; DSP_DESIGN.md section 8).
    const Probe probes[] = {
        {205, 0.01f, 100.0f},  // 0.05 fs
        {410, 0.01f, 95.0f},   // 0.10 fs
        {819, 0.01f, 100.0f},  // 0.20 fs
        {1229, 0.01f, 100.0f}, // 0.30 fs
        {1434, 0.01f, 90.0f},  // 0.35 fs
        {1638, 0.05f, 80.0f},  // 0.40 fs: the last probe before the transition band
    };
    for (const Probe& probe : probes) {
        HalfBandUpsampler up;
        up.prepare(nrt, 1, d);
        const std::vector<float> in = tone(probe.cycles, kN / 2);
        std::vector<float> high(kN);
        // Two passes: the first fills the history so the analysed block is steady state.
        up.process(0, in.data(), kN / 2, high.data());
        up.process(0, in.data(), kN / 2, high.data());
        const std::vector<float> magnitude = spectrum(nrt, high);
        const float wanted = decibels(magnitude[probe.cycles]);
        const float image = decibels(magnitude[kN / 2 - probe.cycles]);
        std::printf("halfband up: %.2f fs: %.3f dB, image %.1f dB below\n", probe.cycles / static_cast<double>(kN / 2),
                    static_cast<double>(wanted), static_cast<double>(wanted - image));
        KEEL_CHECK(std::fabs(wanted) < probe.maxDroopDb);
        KEEL_CHECK(wanted - image > probe.minImageDb);
    }
}

KEEL_TEST(dsp_halfband_downsampler_rejects_aliases_and_round_trips_exactly) {
    const NonRealtime nrt;
    const HalfBandDesign d = HalfBandDesign::make(Oversampler::kDefaultTaps, Oversampler::kDefaultBeta);

    // A tone above the fold (0.375 of the high rate = 0.75 of the low rate) aliases to 0.25 of the low rate.
    {
        HalfBandDownsampler down;
        down.prepare(nrt, 1, d);
        const std::vector<float> high = tone(3072, kN); // 0.375 fs_high
        std::vector<float> low(kN / 2);
        down.process(0, high.data(), kN / 2, low.data());
        down.process(0, high.data(), kN / 2, low.data());
        std::vector<float> padded = low;
        padded.resize(kN, 0.0f);
        // The analysis of kN/2 low-rate samples zero-padded to kN: the alias lands on bin 2048 of kN... use a
        // direct measurement instead: RMS of the decimated signal against the tone's RMS.
        double energy = 0.0;
        for (const float v : low) {
            energy += static_cast<double>(v) * static_cast<double>(v);
        }
        const double rms = std::sqrt(energy / static_cast<double>(low.size()));
        const double rejectionDb = -20.0 * std::log10(rms / std::sqrt(0.5));
        std::printf("halfband down: alias at 0.75 fs rejected by %.1f dB\n", rejectionDb);
        KEEL_CHECK(rejectionDb > 80.0);
    }
    // An in-band tone passes: 0.2 of the low rate.
    {
        HalfBandDownsampler down;
        down.prepare(nrt, 1, d);
        const std::vector<float> high = tone(819, kN); // 0.1 fs_high = 0.2 fs_low
        std::vector<float> low(kN / 2);
        down.process(0, high.data(), kN / 2, low.data());
        down.process(0, high.data(), kN / 2, low.data());
        double energy = 0.0;
        for (const float v : low) {
            energy += static_cast<double>(v) * static_cast<double>(v);
        }
        const double gainDb = 20.0 * std::log10(std::sqrt(energy / static_cast<double>(low.size())) / std::sqrt(0.5));
        KEEL_CHECK(std::fabs(gainDb) < 0.01);
    }
    // Round trip of an impulse: exactly (N - 1) / 2 frames later, with the energy in one sample.
    {
        HalfBandUpsampler up;
        HalfBandDownsampler down;
        up.prepare(nrt, 1, d);
        down.prepare(nrt, 1, d);
        std::vector<float> in(256, 0.0f);
        in[10] = 1.0f;
        std::vector<float> high(512);
        std::vector<float> out(256);
        up.process(0, in.data(), 256, high.data());
        down.process(0, high.data(), 256, out.data());
        std::size_t peak = 0;
        for (std::size_t i = 1; i < out.size(); ++i) {
            if (std::fabs(out[i]) > std::fabs(out[peak])) {
                peak = i;
            }
        }
        KEEL_CHECK_EQ(peak, static_cast<std::size_t>(10 + d.centre()));
        KEEL_CHECK(out[peak] > 0.9f);
        float tail = 0.0f;
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (i != peak) {
                tail = std::fmax(tail, std::fabs(out[i]));
            }
        }
        KEEL_CHECK(tail < 0.05f);
    }
    // Round trip of a 0.2 fs tone: the delayed input, to a small error.
    {
        HalfBandUpsampler up;
        HalfBandDownsampler down;
        up.prepare(nrt, 1, d);
        down.prepare(nrt, 1, d);
        const std::vector<float> in = tone(410, 2048); // 0.2 fs over 2048 samples
        std::vector<float> high(4096);
        std::vector<float> out(2048);
        up.process(0, in.data(), 2048, high.data());
        down.process(0, high.data(), 2048, out.data());
        float worst = 0.0f;
        for (std::size_t i = 200; i < 2048; ++i) {
            worst = std::fmax(worst, std::fabs(out[i] - in[i - d.centre()]));
        }
        std::printf("halfband round trip of a 0.2 fs tone: worst error %.2e\n", static_cast<double>(worst));
        KEEL_CHECK(worst < 2e-3f);
    }
}

KEEL_TEST(dsp_oversampler_cascade_has_integer_latency_and_is_partition_independent) {
    const NonRealtime nrt;
    for (const std::uint32_t factor : {1u, 2u, 4u}) {
        Oversampler os;
        os.prepare(nrt, 2, factor, 64);
        KEEL_CHECK_EQ(os.factor(), factor);
        const std::uint32_t expectedLatency = factor == 1 ? 0u : (factor == 2 ? 31u : 47u); // (62 + 62 * 2 + pad 2) / 4
        KEEL_CHECK_EQ(os.latency(), expectedLatency);
        if (factor == 4) {
            KEEL_CHECK_EQ(os.padFrames(), 2u);
        }

        // An impulse comes back exactly latency() frames later.
        std::vector<float> in(256, 0.0f);
        in[5] = 1.0f;
        std::vector<float> inner(256 * factor);
        std::vector<float> out(256);
        for (std::uint32_t block = 0; block < 4; ++block) { // 64-frame blocks
            os.up(0, in.data() + block * 64, 64, inner.data() + block * 64 * factor);
            os.down(0, inner.data() + block * 64 * factor, 64, out.data() + block * 64);
        }
        std::size_t peak = 0;
        for (std::size_t i = 1; i < out.size(); ++i) {
            if (std::fabs(out[i]) > std::fabs(out[peak])) {
                peak = i;
            }
        }
        KEEL_CHECK_EQ(peak, static_cast<std::size_t>(5 + os.latency()));
        KEEL_CHECK(out[peak] > 0.85f);

        // Partition independence: 64-frame blocks against a mix of 1, 7, 13 and 50.
        Oversampler cut;
        cut.prepare(nrt, 2, factor, 64);
        const std::vector<float> ramp = tone(37, 256);
        std::vector<float> whole(256);
        std::vector<float> pieces(256);
        {
            std::vector<float> scratch(256 * factor);
            for (std::uint32_t block = 0; block < 4; ++block) {
                os.up(1, ramp.data() + block * 64, 64, scratch.data());
                os.down(1, scratch.data(), 64, whole.data() + block * 64);
            }
        }
        {
            const std::uint32_t sizes[] = {1, 7, 13, 50, 64, 33};
            std::uint32_t offset = 0;
            std::size_t index = 0;
            std::vector<float> scratch(64 * factor);
            while (offset < 256) {
                std::uint32_t n = sizes[index++ % 6];
                if (n > 256 - offset) {
                    n = 256 - offset;
                }
                cut.up(1, ramp.data() + offset, n, scratch.data());
                cut.down(1, scratch.data(), n, pieces.data() + offset);
                offset += n;
            }
        }
        KEEL_CHECK(whole == pieces);
    }

    Oversampler os;
    os.prepare(nrt, 1, 4, 64);
    std::vector<float> in(64, 0.1f);
    std::vector<float> inner(256);
    std::vector<float> out(64);
    KEEL_CHECK_REALTIME_SAFE("oversampler up and down", [&]() noexcept {
        os.up(0, in.data(), 64, inner.data());
        os.down(0, inner.data(), 64, out.data());
    });
    os.reset();
    KEEL_CHECK(std::isfinite(out[63]));
}
