#include <keel/dsp/true_peak.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <vector>

using namespace keel;

namespace {

constexpr double kPi = std::numbers::pi;

double toDb(double ratio) {
    return 20.0 * std::log10(ratio);
}

float checkedTick(dsp::TruePeakDetector<float>& detector, std::uint32_t channel,
                  float input) noexcept KEEL_RT {
    return detector.tick(channel, input);
}

float checkedProcess(dsp::TruePeakDetector<float>& detector, std::uint32_t channel, const float* input,
                     std::uint32_t frames) noexcept KEEL_RT {
    return detector.process(channel, input, frames);
}

void checkedReset(dsp::TruePeakDetector<float>& detector) noexcept KEEL_RT {
    detector.reset();
}

double checkedTickDouble(dsp::TruePeakDetector<double>& detector, double input) noexcept KEEL_RT {
    return detector.tick(0, input);
}

// Deterministic test noise in [-1, 1).
struct Lcg {
    std::uint32_t state = 0x2545F491u;
    double next() {
        state = state * 1664525u + 1013904223u;
        return static_cast<double>(state >> 8) / 8388608.0 - 1.0;
    }
};

} // namespace

KEEL_TEST(dsp_true_peak_prepare_selects_the_annex_factor_and_a_whole_sample_latency) {
    base::NonRealtime nrt;
    dsp::TruePeakDetector<float> detector;
    KEEL_CHECK_EQ(detector.factor(), 0u);
    KEEL_CHECK_EQ(detector.latency(), 0u);
    for (const double rate : {0.0, 7999.0, 768001.0, std::numeric_limits<double>::quiet_NaN()}) {
        KEEL_CHECK(!detector.prepare(nrt, rate, 2));
    }
    KEEL_CHECK(!detector.prepare(nrt, 48000.0, 0));
    KEEL_CHECK(!detector.prepare(nrt, 48000.0, dsp::TruePeakDetector<float>::kMaxChannels + 1));
    KEEL_CHECK_EQ(detector.factor(), 0u);

    struct Expected {
        double rate;
        std::uint32_t factor;
        std::uint32_t latency;
    };
    for (const Expected expected :
         {Expected{8000.0, 4, 24}, Expected{44100.0, 4, 24}, Expected{48000.0, 4, 24},
          Expected{88199.0, 4, 24}, Expected{88200.0, 2, 24}, Expected{96000.0, 2, 24},
          Expected{176400.0, 1, 0}, Expected{192000.0, 1, 0}, Expected{768000.0, 1, 0}}) {
        KEEL_REQUIRE(detector.prepare(nrt, expected.rate, 3));
        KEEL_CHECK_EQ(detector.factor(), expected.factor);
        KEEL_CHECK_EQ(detector.latency(), expected.latency);
        KEEL_CHECK_EQ(detector.channels(), 3u);
        // An impulse reads exactly 1 at the tick latency() samples later, and less at every other tick:
        // the oversampled point that coincides with an input sample is that sample.
        std::vector<float> readings;
        for (std::uint32_t i = 0; i < 200; ++i) {
            readings.push_back(detector.tick(1, i == 50 ? 1.0f : 0.0f));
        }
        const auto peak = std::max_element(readings.begin(), readings.end());
        KEEL_CHECK_EQ(static_cast<std::uint32_t>(peak - readings.begin()), 50 + expected.latency);
        KEEL_CHECK_EQ(*peak, 1.0f);
        KEEL_CHECK_EQ(std::count(readings.begin(), readings.end(), 1.0f), 1);
        // A failed preparation keeps the previous one.
        KEEL_CHECK(!detector.prepare(nrt, 1.0, 3));
        KEEL_CHECK_EQ(detector.factor(), expected.factor);
    }

    // A constant reads as itself at every oversampled point once the history is full.
    KEEL_REQUIRE(detector.prepare(nrt, 48000.0, 1));
    float worst = 0.0f;
    for (std::uint32_t i = 0; i < 400; ++i) {
        const float reading = detector.tick(0, 0.25f);
        if (i >= 2 * dsp::TruePeakDetector<float>::kTapsPerPhase) {
            worst = std::max(worst, std::abs(reading - 0.25f));
        }
    }
    KEEL_CHECK(worst <= 1e-6f);

    // Non-finite input reads +infinity for its own tick and enters the history as zero. A lone zero among
    // constants of 0.5 then rings by the interpolator's largest sidelobe at an oversampled point (the sinc
    // at 1.5 samples, -0.212), so the reading stays at or below 0.5 * 1.212.
    detector.reset();
    for (const float invalid :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
          -std::numeric_limits<float>::infinity()}) {
        KEEL_CHECK_EQ(detector.tick(0, invalid), std::numeric_limits<float>::infinity());
        float after = 0.0f;
        for (std::uint32_t i = 0; i < 200; ++i) {
            after = std::max(after, detector.tick(0, 0.5f));
        }
        KEEL_CHECK(std::isfinite(after) && after <= 0.608f);
    }
    KEEL_CHECK_EQ(detector.process(0, nullptr, 0), 0.0f);
}

KEEL_TEST(dsp_true_peak_reads_a_quarter_rate_sine_at_45_degrees_as_0_db) {
    // ITU-R BS.1770-5 Annex 2 Attachment 1's example: every sample of this tone is 3.01 dB below its peak.
    base::NonRealtime nrt;
    constexpr std::uint32_t count = 4800;
    std::vector<double> tone(count);
    for (std::uint32_t n = 0; n < count; ++n) {
        tone[n] = std::sin(0.5 * kPi * n + 0.25 * kPi);
    }
    double samplePeak = 0.0;
    for (const double sample : tone) {
        samplePeak = std::max(samplePeak, std::abs(sample));
    }
    KEEL_CHECK_NEAR(toDb(samplePeak), -3.0103, 0.0005);

    dsp::TruePeakDetector<double> wide;
    dsp::TruePeakDetector<float> narrow;
    KEEL_REQUIRE(wide.prepare(nrt, 48000.0, 1));
    KEEL_REQUIRE(narrow.prepare(nrt, 48000.0, 1));
    double widePeak = 0.0;
    float narrowPeak = 0.0f;
    // The abrupt start rings through the interpolator; read after two filter lengths.
    for (std::uint32_t n = 0; n < count; ++n) {
        const double a = wide.tick(0, tone[n]);
        const float b = narrow.tick(0, static_cast<float>(tone[n]));
        if (n >= 96) {
            widePeak = std::max(widePeak, a);
            narrowPeak = std::max(narrowPeak, b);
        }
    }
    std::printf(
        "fs/4 sine at 45 degrees, 48 kHz: sample peak %.4f dB, true peak %.5f dB (double) %.5f dB (float)\n",
        toDb(samplePeak), toDb(widePeak), toDb(static_cast<double>(narrowPeak)));
    KEEL_CHECK_NEAR(toDb(widePeak), 0.0, 0.1);
    KEEL_CHECK_NEAR(toDb(static_cast<double>(narrowPeak)), 0.0, 0.1);
}

KEEL_TEST(dsp_true_peak_reads_the_two_harmonic_series_as_unity) {
    // (2 / sqrt 3)(sin t + sin 3t / 6) peaks at t = pi / 3 with exactly 1, and its curvature there equals
    // a unit sine's, so the worst miss between oversampled points is the fundamental's: at most
    // 20 log10 cos(pi f / (factor fs)). The interpolator adds at most 0.01 dB either way (section 3 of
    // docs/LOUDNESS_METERING.md: every point within -60 dB of an ideal delay below 20 kHz).
    base::NonRealtime nrt;
    const double scale = 2.0 / std::sqrt(3.0);
    double worstUnder = 0.0;
    double worstOver = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
        dsp::TruePeakDetector<double> detector;
        KEEL_REQUIRE(detector.prepare(nrt, rate, 1));
        for (const double fundamental : {50.0, 997.0, 3000.0, 6000.0}) {
            for (const double phase : {0.0, 0.3, 1.1}) {
                const auto count = static_cast<std::uint32_t>(std::max(4096.0, 3.0 * rate / fundamental));
                detector.reset();
                double peak = 0.0;
                for (std::uint32_t n = 0; n < count; ++n) {
                    const double t = 2.0 * kPi * fundamental * n / rate + phase;
                    const double reading = detector.tick(0, scale * (std::sin(t) + std::sin(3.0 * t) / 6.0));
                    if (n >= 96) {
                        peak = std::max(peak, reading);
                    }
                }
                const double geometric = -toDb(std::cos(kPi * fundamental / (rate * detector.factor())));
                worstUnder = std::max(worstUnder, -toDb(peak));
                worstOver = std::max(worstOver, toDb(peak));
                KEEL_CHECK(-toDb(peak) <= geometric + 0.01);
                KEEL_CHECK(toDb(peak) <= 0.01);
            }
        }
    }
    std::printf("two-harmonic series: worst under-read %.5f dB, worst over-read %.5f dB\n", worstUnder,
                worstOver);
}

KEEL_TEST(dsp_true_peak_readings_do_not_depend_on_block_partition_reset_or_other_channels) {
    base::NonRealtime nrt;
    constexpr std::uint32_t count = 6000;
    std::vector<float> left(count), right(count);
    Lcg noise;
    for (std::uint32_t i = 0; i < count; ++i) {
        left[i] =
            static_cast<float>(0.6 * std::sin(0.37 * i) + 0.3 * std::sin(2.71 * i) + 0.1 * noise.next());
        right[i] = static_cast<float>(0.9 * std::sin(1.93 * i + 0.4) + 0.05 * noise.next());
    }
    const std::vector<std::vector<std::uint32_t>> plans = {
        {1}, {7}, {64}, {0, 1, 257, 3}, {4096}, {13, 0, 999, 2}};
    for (const double rate : {44100.0, 96000.0, 192000.0}) {
        // Reference: one tick at a time, channel 1 fed nothing but zeros.
        dsp::TruePeakDetector<float> reference;
        KEEL_REQUIRE(reference.prepare(nrt, rate, 2));
        std::vector<float> perTick(count);
        for (std::uint32_t i = 0; i < count; ++i) {
            perTick[i] = reference.tick(0, left[i]);
        }
        for (const auto& plan : plans) {
            dsp::TruePeakDetector<float> split;
            KEEL_REQUIRE(split.prepare(nrt, rate, 2));
            std::uint32_t offset = 0;
            std::size_t block = 0;
            bool identical = true;
            while (offset < count) {
                const std::uint32_t frames = std::min(plan[block++ % plan.size()], count - offset);
                const float peak = split.process(0, left.data() + offset, frames);
                static_cast<void>(split.process(1, right.data() + offset, frames));
                const float expected = frames == 0 ? 0.0f
                                                   : *std::max_element(perTick.begin() + offset,
                                                                       perTick.begin() + offset + frames);
                identical = identical && peak == expected;
                offset += frames;
            }
            KEEL_CHECK(identical);
            // The histories agree too: the next readings match bit for bit.
            dsp::TruePeakDetector<float> continuation;
            KEEL_REQUIRE(continuation.prepare(nrt, rate, 2));
            static_cast<void>(continuation.process(0, left.data(), count));
            bool continues = true;
            for (std::uint32_t i = 0; i < 300; ++i) {
                continues = continues && split.tick(0, right[i]) == continuation.tick(0, right[i]);
            }
            KEEL_CHECK(continues);
        }
        // reset() restores the fresh sequence.
        reference.reset();
        bool fresh = true;
        for (std::uint32_t i = 0; i < count; ++i) {
            fresh = fresh && reference.tick(0, left[i]) == perTick[i];
        }
        KEEL_CHECK(fresh);
        // Float and double agree to float rounding: a row rounds 48 coefficients and 48 products and adds
        // 48 terms, each step off by at most FLT_EPSILON / 2 of a partial sum bounded by sum|row| max|x|.
        dsp::TruePeakDetector<double> wide;
        KEEL_REQUIRE(wide.prepare(nrt, rate, 1));
        double worst = 0.0;
        double largest = 0.0;
        for (std::uint32_t i = 0; i < count; ++i) {
            const double a = wide.tick(0, static_cast<double>(left[i]));
            worst = std::max(worst, std::abs(a - static_cast<double>(perTick[i])));
            largest = std::max(largest, std::abs(static_cast<double>(left[i])));
        }
        std::vector<double> rows(3 * dsp::detail::kTruePeakTapsPerPhase);
        dsp::detail::designTruePeakRows(4, dsp::detail::kTruePeakTapsPerPhase,
                                        dsp::detail::kTruePeakKaiserBeta, rows.data());
        double rowSum = 0.0;
        for (std::uint32_t point = 0; point < 3; ++point) {
            double sum = 0.0;
            for (std::uint32_t tap = 0; tap < dsp::detail::kTruePeakTapsPerPhase; ++tap) {
                sum += std::abs(rows[point * dsp::detail::kTruePeakTapsPerPhase + tap]);
            }
            rowSum = std::max(rowSum, sum);
        }
        const double bound = 145.0 * static_cast<double>(std::numeric_limits<float>::epsilon()) / 2.0 * rowSum * largest;
        std::printf("float against double at %.0f Hz: worst %.2e, bound %.2e\n", rate, worst, bound);
        KEEL_CHECK(worst <= bound);
    }
}

KEEL_TEST(dsp_true_peak_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    base::NonRealtime nrt;
    dsp::TruePeakDetector<float> detector;
    dsp::TruePeakDetector<double> wide;
    KEEL_REQUIRE(detector.prepare(nrt, 48000.0, 2));
    KEEL_REQUIRE(wide.prepare(nrt, 96000.0, 1));
    std::array<float, 512> block{};
    for (std::size_t i = 0; i < block.size(); ++i) {
        block[i] = static_cast<float>(std::sin(0.3 * static_cast<double>(i)));
    }
    float peak = 0.0f;
    double widePeak = 0.0;
    std::uint32_t violations = 0;
    testing::RealtimeProbe::reset();
    {
        testing::RealtimeProbe probe;
        checkedReset(detector);
        peak = checkedProcess(detector, 1, block.data(), static_cast<std::uint32_t>(block.size()));
        for (std::size_t i = 0; i < 64; ++i) {
            peak = std::max(peak, checkedTick(detector, 0, block[i]));
        }
        for (int i = 0; i < 64; ++i) {
            widePeak = checkedTickDouble(wide, 0.5);
        }
        violations = testing::RealtimeProbe::violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK(peak > 0.9f);
    // A constant reads as itself once it fills the history.
    KEEL_CHECK_NEAR(widePeak, 0.5, 1e-12);
}
