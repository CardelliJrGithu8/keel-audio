#include <keel/dsp/detail/loudness_histogram.hpp>
#include <keel/dsp/loudness.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <limits>
#include <memory>
#include <numbers>
#include <vector>

using namespace keel;

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kInf = std::numeric_limits<double>::infinity();

// ITU-R BS.1770-5 Table 1 (stage 1) and Table 2 (stage 2) at 48 kHz: b0, b1, b2, a1, a2.
constexpr std::array<double, 5> kPublishedShelf = {1.53512485958697, -2.69169618940638, 1.19839281085285,
                                                   -1.69065929318241, 0.73248077421585};
constexpr std::array<double, 5> kPublishedHighPass = {1.0, -2.0, 1.0, -1.99004745483398, 0.99007225036621};

struct Prototype {
    double frequency;
    double q;
    double high;
    double mid;
    double low;
};

// Inverts a bilinear-transform biquad of H(s) = (high s^2 + mid s / Q + low) / (s^2 + s / Q + 1): z = 1 and
// z = -1 evaluate the prototype at s = 0 and s = infinity, b0 - b2 and 1 - a2 carry the s term, and
// (1 + a1 + a2) / (1 - a1 + a2) is k^2 with k = tan(pi f0 / fs).
Prototype invert(const std::array<double, 5>& c, double rate) {
    const double b0 = c[0];
    const double b1 = c[1];
    const double b2 = c[2];
    const double a1 = c[3];
    const double a2 = c[4];
    const double k = std::sqrt((1.0 + a1 + a2) / (1.0 - a1 + a2));
    return {rate / kPi * std::atan(k), k * (1.0 - a1 + a2) / (2.0 * (1.0 - a2)),
            (b0 - b1 + b2) / (1.0 - a1 + a2), (b0 - b2) / (1.0 - a2), (b0 + b1 + b2) / (1.0 + a1 + a2)};
}

double analog(const Prototype& p, double frequency) {
    const std::complex<double> s(0.0, frequency / p.frequency);
    return std::abs((p.high * s * s + p.mid * s / p.q + p.low) / (s * s + s / p.q + 1.0));
}

double digital(double b0, double b1, double b2, double a1, double a2, double frequency, double rate) {
    const std::complex<double> z = std::polar(1.0, -2.0 * kPi * frequency / rate);
    return std::abs((b0 + b1 * z + b2 * z * z) / (1.0 + a1 * z + a2 * z * z));
}

double digital(const std::array<double, 5>& c, double frequency, double rate) {
    return digital(c[0], c[1], c[2], c[3], c[4], frequency, rate);
}

// A section's magnitude with the rounding its evaluation can add. Near z = 1 the numerator and the
// denominator are small sums of O(1) terms (the 38 Hz high-pass at 192 kHz keeps six or seven digits at
// 20 Hz), so each can move by about 16 eps of its coefficient sum.
struct Response {
    double magnitude;
    double roundingDb;
};

Response response(const dsp::KWeighting::Section& s, double frequency, double rate) {
    const std::complex<double> z = std::polar(1.0, -2.0 * kPi * frequency / rate);
    const double numerator = std::abs(s.b0 + s.b1 * z + s.b2 * z * z);
    const double denominator = std::abs(1.0 + s.a1 * z + s.a2 * z * z);
    const double numeratorScale = std::abs(s.b0) + std::abs(s.b1) + std::abs(s.b2);
    const double denominatorScale = 1.0 + std::abs(s.a1) + std::abs(s.a2);
    const double eps = std::numeric_limits<double>::epsilon();
    return {numerator / denominator, 20.0 / std::log(10.0) * 16.0 * eps *
                                         (numeratorScale / numerator + denominatorScale / denominator)};
}

double toDb(double ratio) {
    return 20.0 * std::log10(ratio);
}
double loudness(double energy) {
    return -0.691 + 10.0 * std::log10(energy);
}
double energyOf(double lufs) {
    return std::pow(10.0, (lufs + 0.691) / 10.0);
}
bool near(double value, double expected, double tolerance) {
    return std::abs(value - expected) <= tolerance;
}

struct Lcg {
    std::uint32_t state = 0x9E3779B9u;
    double next() {
        state = state * 1664525u + 1013904223u;
        return static_cast<double>(state >> 8) / 8388608.0 - 1.0;
    }
    double gaussian() {
        const double u1 = std::max(0.5 * (next() + 1.0), 1e-12);
        const double u2 = 0.5 * (next() + 1.0);
        return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * kPi * u2);
    }
};

// Slices completed after `frames` frames: slice boundaries sit at floor((k hop + 5) / 10).
std::uint64_t slicesAfter(std::uint64_t frames, std::uint32_t hop) {
    std::uint64_t k = frames * 10 / hop + 2;
    while (k > 0 && (k * hop + 5) / 10 > frames) {
        --k;
    }
    return k;
}

bool sameReadings(const dsp::LoudnessReadings& a, const dsp::LoudnessReadings& b) {
    return a.momentary == b.momentary && a.shortTerm == b.shortTerm && a.integrated == b.integrated &&
           a.loudnessRange == b.loudnessRange && a.maxMomentary == b.maxMomentary &&
           a.maxShortTerm == b.maxShortTerm;
}

// A stereo programme: quiet tone, loud passage, silence, then a slowly modulated passage, with noise.
void programme(double rate, std::size_t frames, std::vector<float>& left, std::vector<float>& right) {
    left.resize(frames);
    right.resize(frames);
    Lcg noise;
    for (std::size_t n = 0; n < frames; ++n) {
        const double t = static_cast<double>(n) / rate;
        const double level =
            t < 3.0 ? 0.05 : (t < 5.0 ? 0.3 : (t < 6.0 ? 0.0 : 0.12 * (1.0 + std::sin(0.9 * t))));
        left[n] = static_cast<float>(level * (std::sin(2.0 * kPi * 440.0 * t) + 0.3 * noise.next()));
        right[n] =
            static_cast<float>(level * (0.7 * std::sin(2.0 * kPi * 3000.0 * t + 0.5) + 0.2 * noise.next()));
    }
}

// 4800 samples of a 1 kHz tone at 48 kHz: exactly 100 periods, so blocks repeat seamlessly.
std::vector<float> toneBlock(double levelDb) {
    std::vector<float> block(4800);
    const double amplitude = std::pow(10.0, levelDb / 20.0);
    for (std::size_t n = 0; n < block.size(); ++n) {
        block[n] = static_cast<float>(amplitude * std::sin(2.0 * kPi * static_cast<double>(n) / 48.0));
    }
    return block;
}

void feedStereo(dsp::LoudnessMeter& meter, const std::vector<float>& block, int repeats) {
    const std::array<const float*, 2> channels{block.data(), block.data()};
    for (int i = 0; i < repeats; ++i) {
        meter.process(channels.data(), static_cast<std::uint32_t>(block.size()));
    }
}

void checkedProcess(dsp::LoudnessMeter& meter, const float* const* channels,
                    std::uint32_t frames) noexcept KEEL_RT {
    meter.process(channels, frames);
}

void checkedProcessWide(dsp::LoudnessMeter& meter, const double* const* channels,
                        std::uint32_t frames) noexcept KEEL_RT {
    meter.process(channels, frames);
}

double checkedReadings(dsp::LoudnessMeter& meter) noexcept KEEL_RT {
    meter.setChannelWeight(0, 1.0);
    meter.setIntegrationEnabled(true);
    const dsp::LoudnessReadings readings = meter.readings();
    return readings.integrated + readings.loudnessRange + meter.momentary() + meter.shortTerm();
}

void checkedResets(dsp::LoudnessMeter& meter) noexcept KEEL_RT {
    meter.reset();
    meter.resetIntegration();
}

} // namespace

KEEL_TEST(dsp_loudness_maximum_short_term_never_falls_when_a_setter_runs) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P6): maxShortTerm() is the largest
    // short-term loudness since reset() or resetIntegration(), the two calls that clear it, so no other
    // setter may lower it. A setChannelWeight() that zeroed it survived every suite, because every call
    // there came before processing or a reset. The programme's loud passage ends at 5 s; from 5.5 s the
    // weights move and integration pauses and resumes, and the maximum read after every block must never
    // fall.
    const base::NonRealtime nrt;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        dsp::LoudnessMeter meter;
        KEEL_REQUIRE(meter.prepare(nrt, {rate, 2}));
        std::vector<float> left;
        std::vector<float> right;
        const auto frames = static_cast<std::size_t>(8.0 * rate);
        programme(rate, frames, left, right);
        constexpr std::uint32_t kBlock = 1000;
        double previous = -std::numeric_limits<double>::infinity();
        double atSetters = previous;
        std::uint32_t falls = 0;
        for (std::size_t at = 0; at < frames; at += kBlock) {
            const double t = static_cast<double>(at) / rate;
            const double nextT = static_cast<double>(at + kBlock) / rate;
            const auto crosses = [t, nextT](double when) { return t <= when && when < nextT; };
            if (crosses(5.5)) {
                atSetters = meter.maxShortTerm();
                meter.setChannelWeight(0, 0.5);
            }
            if (crosses(6.5)) {
                meter.setIntegrationEnabled(false);
            }
            if (crosses(7.0)) {
                meter.setIntegrationEnabled(true);
                meter.setChannelWeight(1, 2.0);
            }
            const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(kBlock, frames - at));
            const std::array<const float*, 2> channels{left.data() + at, right.data() + at};
            meter.process(channels.data(), count);
            const double now = meter.maxShortTerm();
            falls += now < previous ? 1u : 0u;
            previous = now;
        }
        const bool ok = falls == 0 && std::isfinite(atSetters) && previous >= atSetters;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: maximum short-term %.2f LUFS when the setters start, %.2f at the end, %u falls%s\n", rate,
                    atSetters, previous, falls, ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_loudness_k_weighting_design_reproduces_the_published_48k_coefficients) {
    const Prototype shelf = invert(kPublishedShelf, 48000.0);
    const Prototype high = invert(kPublishedHighPass, 48000.0);
    std::printf("K-weighting fit: shelf f0 %.10f Hz Q %.12f high %.12f mid %.12f low %.3e; "
                "high-pass f0 %.10f Hz Q %.12f gain %.12f\n",
                shelf.frequency, shelf.q, shelf.high, shelf.mid, shelf.low - 1.0, high.frequency, high.q,
                high.high);
    const auto relative = [](double a, double b) { return std::abs(a - b) / std::abs(b); };
    KEEL_CHECK(relative(shelf.frequency, dsp::KWeighting::kShelfFrequency) <= 1e-12);
    KEEL_CHECK(relative(shelf.q, dsp::KWeighting::kShelfQ) <= 1e-12);
    KEEL_CHECK(relative(shelf.high, dsp::KWeighting::kShelfHighGain) <= 1e-12);
    KEEL_CHECK(relative(shelf.mid, dsp::KWeighting::kShelfMidGain) <= 1e-12);
    KEEL_CHECK(std::abs(shelf.low - dsp::KWeighting::kShelfLowGain) <= 1e-12);
    KEEL_CHECK(relative(high.frequency, dsp::KWeighting::kHighPassFrequency) <= 1e-12);
    KEEL_CHECK(relative(high.q, dsp::KWeighting::kHighPassQ) <= 1e-12);
    KEEL_CHECK(relative(high.high, dsp::KWeighting::kHighPassGain) <= 1e-12);
    KEEL_CHECK(high.mid == 0.0 && high.low == 0.0);

    const dsp::KWeighting design = dsp::KWeighting::design(48000.0);
    const std::array<double, 5> shelfDesign = {design.shelf.b0, design.shelf.b1, design.shelf.b2,
                                               design.shelf.a1, design.shelf.a2};
    const std::array<double, 5> highDesign = {design.highPass.b0, design.highPass.b1, design.highPass.b2,
                                              design.highPass.a1, design.highPass.a2};
    double worst = 0.0;
    for (std::size_t i = 0; i < 5; ++i) {
        worst = std::max({worst, std::abs(shelfDesign[i] - kPublishedShelf[i]),
                          std::abs(highDesign[i] - kPublishedHighPass[i])});
    }
    std::printf("K-weighting at 48 kHz: largest coefficient difference from BS.1770-5 %.3e\n", worst);
    KEEL_CHECK(worst <= 1e-6);

    // A three-parameter shelf (mid = sqrt(high), low = 1) cannot reproduce the table to that precision.
    const Prototype reduced{shelf.frequency, shelf.q, shelf.high, std::sqrt(shelf.high), 1.0};
    const double k = std::tan(kPi * reduced.frequency / 48000.0);
    const double d = 1.0 + k / reduced.q + k * k;
    const double b0 = (reduced.high + reduced.mid * k / reduced.q + k * k) / d;
    std::printf("three-parameter shelf: b0 differs by %.3e\n", std::abs(b0 - kPublishedShelf[0]));
    KEEL_CHECK(std::abs(b0 - kPublishedShelf[0]) > 1e-6);
}

KEEL_TEST(dsp_loudness_k_weighting_follows_the_prototype_at_every_rate) {
    // Requirement declared before measuring: at 44.1 kHz and above, within 0.1 dB of both the continuous
    // prototype and the published 48 kHz filter up to 20 kHz. Lower rates are printed, not asserted.
    const Prototype shelf = invert(kPublishedShelf, 48000.0);
    const Prototype high = invert(kPublishedHighPass, 48000.0);
    std::puts("K-weighting response: rate,frequency_hz,design_db,prototype_db,published_48k_db");
    double worstIdentity = 0.0;
    double worstRounding = 0.0;
    bool identityHolds = true;
    double worstPrototype = 0.0;
    double worstPublished = 0.0;
    for (const double rate :
         {8000.0, 16000.0, 22050.0, 32000.0, 44100.0, 48000.0, 88200.0, 96000.0, 192000.0}) {
        const dsp::KWeighting design = dsp::KWeighting::design(rate);
        double rateWorstPrototype = 0.0;
        double rateWorstPublished = 0.0;
        for (const double frequency : {20.0, 40.0, 100.0, 300.0, 997.0, 1500.0, 2000.0, 3000.0, 5000.0,
                                       8000.0, 12000.0, 16000.0, 20000.0}) {
            if (frequency > 0.4535 * rate) {
                continue;
            }
            const Response shelfResponse = response(design.shelf, frequency, rate);
            const Response highResponse = response(design.highPass, frequency, rate);
            const double measured = toDb(shelfResponse.magnitude * highResponse.magnitude);
            const double rounding = shelfResponse.roundingDb + highResponse.roundingDb + 1e-12;
            const double continuous = toDb(analog(shelf, frequency) * analog(high, frequency));
            const double published = toDb(digital(kPublishedShelf, frequency, 48000.0) *
                                          digital(kPublishedHighPass, frequency, 48000.0));
            // The bilinear transform evaluates the prototype at f0 tan(pi f / fs) / tan(pi f0 / fs).
            const auto warp = [&](const Prototype& p) {
                return p.frequency * std::tan(kPi * frequency / rate) / std::tan(kPi * p.frequency / rate);
            };
            const double predicted = toDb(analog(shelf, warp(shelf)) * analog(high, warp(high)));
            worstIdentity = std::max(worstIdentity, std::abs(measured - predicted));
            worstRounding = std::max(worstRounding, rounding);
            identityHolds = identityHolds && std::abs(measured - predicted) <= rounding;
            rateWorstPrototype = std::max(rateWorstPrototype, std::abs(measured - continuous));
            rateWorstPublished = std::max(rateWorstPublished, std::abs(measured - published));
            std::printf("%.0f,%.0f,%.5f,%.5f,%.5f\n", rate, frequency, measured, continuous, published);
        }
        std::printf(
            "K-weighting at %.0f Hz: worst %.4f dB from the prototype, %.4f dB from the 48 kHz filter\n",
            rate, rateWorstPrototype, rateWorstPublished);
        if (rate >= 44100.0) {
            worstPrototype = std::max(worstPrototype, rateWorstPrototype);
            worstPublished = std::max(worstPublished, rateWorstPublished);
        }
    }
    std::printf(
        "K-weighting against the prewarped prototype: worst %.2e dB, largest rounding allowance %.2e dB\n",
        worstIdentity, worstRounding);
    KEEL_CHECK(identityHolds);
    KEEL_CHECK(worstPrototype <= 0.1);
    KEEL_CHECK(worstPublished <= 0.1);
}

KEEL_TEST(dsp_loudness_prepare_validates_and_lays_out_the_grid) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_CHECK(!meter.prepared());
    const dsp::LoudnessReadings undefined = meter.readings();
    KEEL_CHECK(undefined.momentary == -kInf && undefined.integrated == -kInf &&
               undefined.maxShortTerm == -kInf);
    for (const dsp::LoudnessMeter::Config bad :
         {dsp::LoudnessMeter::Config{0.0, 2}, dsp::LoudnessMeter::Config{7999.0, 2},
          dsp::LoudnessMeter::Config{768001.0, 2},
          dsp::LoudnessMeter::Config{std::numeric_limits<double>::quiet_NaN(), 2},
          dsp::LoudnessMeter::Config{48000.0, 0}, dsp::LoudnessMeter::Config{48000.0, 65}}) {
        KEEL_CHECK(!meter.prepare(nrt, bad));
    }
    struct Layout {
        double rate;
        std::uint32_t channels;
        std::uint32_t hop;
    };
    for (const Layout layout : {Layout{8000.0, 1, 800}, Layout{11025.0, 2, 1103}, Layout{22050.0, 2, 2205},
                                Layout{44100.0, 6, 4410}, Layout{48000.0, 2, 4800},
                                Layout{192000.0, 24, 19200}, Layout{768000.0, 64, 76800}}) {
        KEEL_REQUIRE(meter.prepare(nrt, {layout.rate, layout.channels}));
        KEEL_CHECK_EQ(meter.hopFrames(), layout.hop);
        KEEL_CHECK_EQ(meter.channels(), layout.channels);
        KEEL_CHECK_EQ(meter.sampleRate(), layout.rate);
        KEEL_CHECK_EQ(meter.channelWeight(layout.channels - 1), 1.0);
        KEEL_CHECK(meter.memoryBytes() > 300000 && meter.memoryBytes() < 400000);
    }
    // Momentary is defined exactly at 4 hops and short-term at 30, also when slices are uneven.
    KEEL_REQUIRE(meter.prepare(nrt, {11025.0, 1}));
    std::vector<float> tone(40000);
    for (std::size_t n = 0; n < tone.size(); ++n) {
        tone[n] = static_cast<float>(0.1 * std::sin(0.2 * static_cast<double>(n)));
    }
    const std::array<const float*, 1> channel{tone.data()};
    meter.process(channel.data(), 4411);
    KEEL_CHECK(meter.momentary() == -kInf);
    meter.process(channel.data(), 1);
    KEEL_CHECK(std::isfinite(meter.momentary()));
    meter.process(channel.data(), 33089 - 4412);
    KEEL_CHECK(meter.shortTerm() == -kInf);
    meter.process(channel.data(), 1);
    KEEL_CHECK(std::isfinite(meter.shortTerm()));
    KEEL_CHECK_EQ(meter.framesSinceReset(), 33090u);
    meter.process(static_cast<const float* const*>(nullptr), 0);
    KEEL_CHECK_EQ(meter.framesSinceReset(), 33090u);

    // Failure keeps the preparation; weights survive reset and return to 1 on a new preparation.
    KEEL_CHECK(!meter.prepare(nrt, {0.0, 3}));
    KEEL_CHECK_EQ(meter.sampleRate(), 11025.0);
    KEEL_REQUIRE(meter.prepare(nrt, {48000.0, 3}));
    meter.setChannelWeight(2, 1.41);
    meter.reset();
    KEEL_CHECK_EQ(meter.channelWeight(2), 1.41);
    KEEL_REQUIRE(meter.prepare(nrt, {48000.0, 3}));
    KEEL_CHECK_EQ(meter.channelWeight(2), 1.0);
}

KEEL_TEST(dsp_loudness_readings_are_identical_under_every_block_partition) {
    base::NonRealtime nrt;
    for (const double rate : {48000.0, 11025.0}) {
        const auto frames = static_cast<std::size_t>(12.0 * rate);
        std::vector<float> left;
        std::vector<float> right;
        programme(rate, frames, left, right);
        dsp::LoudnessMeter reference;
        KEEL_REQUIRE(reference.prepare(nrt, {rate, 2}));
        const std::uint32_t hop = reference.hopFrames();
        // Reference readings at every slice boundary, from blocks that end exactly there.
        std::vector<dsp::LoudnessReadings> atSlice{reference.readings()};
        std::size_t done = 0;
        for (std::uint64_t k = 1; (k * hop + 5) / 10 <= frames; ++k) {
            const auto boundary = static_cast<std::size_t>((k * hop + 5) / 10);
            const std::array<const float*, 2> channels{left.data() + done, right.data() + done};
            reference.process(channels.data(), static_cast<std::uint32_t>(boundary - done));
            done = boundary;
            atSlice.push_back(reference.readings());
        }
        std::vector<std::vector<std::uint32_t>> plans = {{1},    {7}, {480}, {512}, {4410}, {0, 1, 1000, 13},
                                                         {65536}};
        Lcg random;
        std::vector<std::uint32_t> randomPlan;
        for (int i = 0; i < 97; ++i) {
            randomPlan.push_back(static_cast<std::uint32_t>(1500.0 * (random.next() + 1.0)));
        }
        plans.push_back(randomPlan);
        for (const auto& plan : plans) {
            dsp::LoudnessMeter split;
            KEEL_REQUIRE(split.prepare(nrt, {rate, 2}));
            std::size_t offset = 0;
            std::size_t block = 0;
            bool identical = true;
            while (offset < frames) {
                const std::size_t count = std::min<std::size_t>(plan[block++ % plan.size()], frames - offset);
                const std::array<const float*, 2> channels{left.data() + offset, right.data() + offset};
                split.process(channels.data(), static_cast<std::uint32_t>(count));
                offset += count;
                const dsp::LoudnessReadings readings = split.readings();
                identical = identical && sameReadings(readings, atSlice[slicesAfter(offset, hop)]) &&
                            readings.integrationSeconds == static_cast<double>(offset) / rate;
            }
            KEEL_CHECK(identical);
        }
        // The double overload reads the same values as the float one.
        const std::vector<double> leftWide(left.begin(), left.end());
        const std::vector<double> rightWide(right.begin(), right.end());
        dsp::LoudnessMeter wide;
        KEEL_REQUIRE(wide.prepare(nrt, {rate, 2}));
        for (std::size_t offset = 0; offset < frames; offset += 333) {
            const std::array<const double*, 2> channels{leftWide.data() + offset, rightWide.data() + offset};
            wide.process(channels.data(),
                         static_cast<std::uint32_t>(std::min<std::size_t>(333, frames - offset)));
        }
        KEEL_CHECK(sameReadings(wide.readings(), atSlice[slicesAfter(frames, hop)]));
        KEEL_CHECK(std::isfinite(wide.integrated()) && std::isfinite(wide.loudnessRange()));
    }
}

KEEL_TEST(dsp_loudness_reset_restores_a_fresh_meter_and_keeps_weights) {
    base::NonRealtime nrt;
    std::vector<float> left;
    std::vector<float> right;
    programme(48000.0, 480000, left, right);
    const std::array<const float*, 3> first{left.data(), right.data(), left.data()};
    const std::array<const float*, 3> second{right.data() + 100000, left.data() + 100000, right.data()};
    dsp::LoudnessMeter used;
    dsp::LoudnessMeter fresh;
    KEEL_REQUIRE(used.prepare(nrt, {48000.0, 3}));
    KEEL_REQUIRE(fresh.prepare(nrt, {48000.0, 3}));
    used.setChannelWeight(2, 0.0);
    fresh.setChannelWeight(2, 0.0);
    used.process(first.data(), 300000);
    used.setIntegrationEnabled(false);
    used.reset();
    KEEL_CHECK(used.integrationEnabled());
    KEEL_CHECK_EQ(used.channelWeight(2), 0.0);
    used.process(second.data(), 350000);
    fresh.process(second.data(), 350000);
    KEEL_CHECK(sameReadings(used.readings(), fresh.readings()));
    KEEL_CHECK_EQ(used.framesSinceReset(), 350000u);
}

KEEL_TEST(dsp_loudness_silence_reads_negative_infinity) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {48000.0, 2}));
    const std::vector<float> zeros(4800, 0.0f);
    const std::vector<float> tone = toneBlock(-23.0);
    feedStereo(meter, zeros, 100);
    dsp::LoudnessReadings r = meter.readings();
    KEEL_CHECK(r.momentary == -kInf && r.shortTerm == -kInf && r.integrated == -kInf &&
               r.loudnessRange == -kInf && r.maxMomentary == -kInf && r.maxShortTerm == -kInf);
    KEEL_CHECK_EQ(r.integrationSeconds, 10.0);

    // After a tone and ten seconds of silence the live windows return to negative infinity, while the
    // integration keeps the tone.
    feedStereo(meter, tone, 50);
    feedStereo(meter, zeros, 100);
    r = meter.readings();
    std::printf("after silence: M %f S %f I %.3f LRA %.3f maxM %.3f maxS %.3f\n", r.momentary, r.shortTerm,
                r.integrated, r.loudnessRange, r.maxMomentary, r.maxShortTerm);
    KEEL_CHECK(r.momentary == -kInf && r.shortTerm == -kInf);
    KEEL_CHECK(r.integrated < -22.9 && r.integrated > -24.0);
    KEEL_CHECK(near(r.maxMomentary, -23.0, 0.1) && near(r.maxShortTerm, -23.0, 0.1));
    KEEL_CHECK(std::isfinite(r.loudnessRange));

    // A channel weighted 0 contributes nothing.
    dsp::LoudnessMeter excluded;
    KEEL_REQUIRE(excluded.prepare(nrt, {48000.0, 1}));
    excluded.setChannelWeight(0, 0.0);
    const std::array<const float*, 1> channel{tone.data()};
    for (int i = 0; i < 50; ++i) {
        excluded.process(channel.data(), 4800);
    }
    KEEL_CHECK(excluded.momentary() == -kInf && excluded.integrated() == -kInf &&
               excluded.maxShortTerm() == -kInf);
}

KEEL_TEST(dsp_loudness_non_finite_input_never_reaches_the_integration) {
    base::NonRealtime nrt;
    const std::vector<float> tone = toneBlock(-23.0);
    for (const float invalid :
         {std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity()}) {
        dsp::LoudnessMeter meter;
        KEEL_REQUIRE(meter.prepare(nrt, {48000.0, 2}));
        feedStereo(meter, tone, 50);
        std::vector<float> spoiled = tone;
        spoiled[100] = invalid;
        const std::array<const float*, 2> channels{spoiled.data(), tone.data()};
        meter.process(channels.data(), 4800);
        KEEL_CHECK(!std::isfinite(meter.momentary()));
        feedStereo(meter, tone, 150);
        const dsp::LoudnessReadings r = meter.readings();
        std::printf("non-finite input: M %.3f S %.3f I %.3f maxM %.3f maxS %.3f\n", r.momentary, r.shortTerm,
                    r.integrated, r.maxMomentary, r.maxShortTerm);
        KEEL_CHECK(near(r.momentary, -23.0, 0.1) && near(r.shortTerm, -23.0, 0.1));
        KEEL_CHECK(near(r.integrated, -23.0, 0.1));
        KEEL_CHECK(near(r.maxMomentary, -23.0, 0.1) && near(r.maxShortTerm, -23.0, 0.1));
    }
}

KEEL_TEST(dsp_loudness_integration_restarts_and_pauses_on_the_grid) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {48000.0, 2}));
    const std::vector<float> loud = toneBlock(-13.0);
    const std::vector<float> normal = toneBlock(-23.0);
    const std::vector<float> quiet = toneBlock(-33.0);

    // Restart: only what follows counts, maxima included.
    feedStereo(meter, normal, 100);
    meter.resetIntegration();
    feedStereo(meter, quiet, 100);
    dsp::LoudnessReadings r = meter.readings();
    std::printf("restart: I %.3f maxM %.3f maxS %.3f LRA %.3f seconds %.2f\n", r.integrated, r.maxMomentary,
                r.maxShortTerm, r.loudnessRange, r.integrationSeconds);
    KEEL_CHECK(near(r.integrated, -33.0, 0.1) && near(r.maxMomentary, -33.0, 0.1) &&
               near(r.maxShortTerm, -33.0, 0.1));
    KEEL_CHECK(r.loudnessRange >= 0.0 && r.loudnessRange < 1.0);
    KEEL_CHECK_EQ(r.integrationSeconds, 10.0);

    // Pause: the loud passage never reaches the integration, while the live readings follow it.
    meter.reset();
    feedStereo(meter, normal, 100);
    meter.setIntegrationEnabled(false);
    KEEL_CHECK(!meter.integrationEnabled());
    feedStereo(meter, loud, 100);
    KEEL_CHECK(near(meter.momentary(), -13.0, 0.1));
    meter.setIntegrationEnabled(true);
    feedStereo(meter, normal, 100);
    r = meter.readings();
    std::printf("pause: I %.3f maxM %.3f maxS %.3f LRA %.3f seconds %.2f\n", r.integrated, r.maxMomentary,
                r.maxShortTerm, r.loudnessRange, r.integrationSeconds);
    KEEL_CHECK(near(r.integrated, -23.0, 0.1) && near(r.maxMomentary, -23.0, 0.1) &&
               near(r.maxShortTerm, -23.0, 0.1));
    KEEL_CHECK_EQ(r.integrationSeconds, 20.0);

    // A restart inside a slice counts windows from the next slice boundary on.
    meter.reset();
    const std::array<const float*, 2> channels{normal.data(), normal.data()};
    meter.process(channels.data(), 250);
    meter.resetIntegration();
    std::vector<float> longer = normal;
    longer.insert(longer.end(), normal.begin(), normal.end());
    longer.insert(longer.end(), normal.begin(), normal.end());
    longer.insert(longer.end(), normal.begin(), normal.end());
    longer.insert(longer.end(), normal.begin(), normal.end());
    const std::array<const float*, 2> rest{longer.data() + 250, longer.data() + 250};
    meter.process(rest.data(), 19200 - 250);
    KEEL_CHECK(std::isfinite(meter.momentary()));
    KEEL_CHECK(meter.maxMomentary() == -kInf);
    const std::array<const float*, 2> more{longer.data() + 19200, longer.data() + 19200};
    meter.process(more.data(), 480);
    KEEL_CHECK(near(meter.maxMomentary(), -23.0, 0.1));
}

KEEL_TEST(dsp_loudness_histogram_gating_error_stays_inside_the_derived_bound) {
    // docs/LOUDNESS_METERING.md section 4: only blocks in the bin that holds the relative threshold can be
    // misclassified; with m such blocks and N exactly gated blocks the integrated loudness moves by at most
    // -10 log10(1 - m / N) LU.
    struct Exact {
        double integrated;
        std::uint64_t gated;
        double threshold;
    };
    const auto exact = [](const std::vector<double>& energies) {
        double sum = 0.0;
        for (const double e : energies) {
            sum += e;
        }
        const double threshold = sum / static_cast<double>(energies.size()) * 0.1;
        double gatedSum = 0.0;
        std::uint64_t gated = 0;
        for (const double e : energies) {
            if (e > threshold) {
                gatedSum += e;
                ++gated;
            }
        }
        return Exact{loudness(gatedSum / static_cast<double>(gated)), gated, threshold};
    };
    auto histogram = std::make_unique<dsp::detail::LoudnessHistogram>();
    const auto compare = [&](const std::vector<double>& energies, const char* name) {
        histogram->clear();
        for (const double e : energies) {
            histogram->add(e);
        }
        const Exact reference = exact(energies);
        const auto gate = histogram->gate(histogram->meanEnergy() * 0.1, false);
        const double measured = loudness(gate.energy / static_cast<double>(gate.count));
        const auto bin = static_cast<std::uint32_t>(
            std::max<std::int64_t>(0, dsp::detail::LoudnessHistogram::binOf(reference.threshold)));
        const double fraction =
            static_cast<double>(histogram->binCount(bin)) / static_cast<double>(reference.gated);
        const double bound = -10.0 * std::log10(1.0 - std::min(fraction, 0.999));
        std::printf("histogram %s: exact %.6f, histogram %.6f, error %.2e LU, threshold-bin fraction %.2e, "
                    "bound %.2e\n",
                    name, reference.integrated, measured, measured - reference.integrated, fraction, bound);
        KEEL_CHECK(std::abs(measured - reference.integrated) <= bound + 1e-9);
        return std::abs(measured - reference.integrated);
    };

    // Programme-like: two overlapping populations spread over tens of LU.
    Lcg random;
    std::vector<double> spread;
    for (int i = 0; i < 200000; ++i) {
        const double level = i % 10 < 7 ? -23.0 + 6.0 * random.gaussian() : -40.0 + 8.0 * random.gaussian();
        spread.push_back(energyOf(std::clamp(level, -69.9, 10.0)));
    }
    KEEL_CHECK(compare(spread, "spread") <= 0.01);

    // Adversarial: n blocks split 0.003 LU either side of a threshold placed mid-bin.
    for (const int n : {10, 100, 460, 5000}) {
        const int loudBlocks = 10000;
        double loudEnergy = 1.0;
        const double threshold = 0.1 * loudBlocks * loudEnergy / (loudBlocks + 0.9 * n);
        const double thresholdLufs = loudness(threshold);
        const double middle = (std::floor((thresholdLufs + 70.0) * 100.0) + 0.5) / 100.0 - 70.0;
        loudEnergy *= energyOf(middle) / threshold;
        std::vector<double> energies(static_cast<std::size_t>(loudBlocks), loudEnergy);
        for (int i = 0; i < n; ++i) {
            energies.push_back(energyOf(middle + (i % 2 == 0 ? 0.003 : -0.003)));
        }
        const double error = compare(energies, "mixed threshold bin");
        const double fraction = (n / 2.0) / (loudBlocks + n / 2.0);
        if (fraction <= 0.0228) {
            KEEL_CHECK(error <= 0.1);
        }
        // A threshold bin holding a single level is resolved exactly, above or below the threshold.
        for (const double side : {0.003, -0.003}) {
            std::vector<double> single(static_cast<std::size_t>(loudBlocks), loudEnergy);
            single.insert(single.end(), static_cast<std::size_t>(n), energyOf(middle + side));
            KEEL_CHECK(compare(single, "single-level threshold bin") <= 1e-9);
        }
    }

    // Loudness range: each percentile is the mean of the bin holding its rank, within 0.01 LU of the exact
    // value, so the range is within 0.02 LU when the gate bin is resolved exactly.
    std::vector<double> levels;
    for (const double e : spread) {
        levels.push_back(loudness(e));
    }
    double sum = 0.0;
    for (const double e : spread) {
        sum += e;
    }
    const double rangeGate = sum / static_cast<double>(spread.size()) * 0.01;
    std::vector<double> kept;
    for (const double e : spread) {
        if (e >= rangeGate) {
            kept.push_back(loudness(e));
        }
    }
    std::sort(kept.begin(), kept.end());
    const std::size_t n = kept.size();
    const double exactRange = kept[static_cast<std::size_t>(std::round(static_cast<double>(n - 1) * 0.95 + 1.0)) - 1] -
                              kept[static_cast<std::size_t>(std::round(static_cast<double>(n - 1) * 0.10 + 1.0)) - 1];
    histogram->clear();
    for (const double e : spread) {
        histogram->add(e);
    }
    const auto gate = histogram->gate(histogram->meanEnergy() * 0.01, true);
    const double measuredRange = loudness(histogram->rankEnergy(gate, ((gate.count - 1) * 95 + 150) / 100)) -
                                 loudness(histogram->rankEnergy(gate, (gate.count - 1 + 15) / 10));
    const auto gateBin = static_cast<std::uint32_t>(
        std::max<std::int64_t>(0, dsp::detail::LoudnessHistogram::binOf(rangeGate)));
    const std::uint64_t shift = histogram->binCount(gateBin) + 1;
    double slack = 0.0;
    for (const double p : {0.10, 0.95}) {
        const auto rank = static_cast<std::size_t>(std::round(static_cast<double>(n - 1) * p + 1.0)) - 1;
        const std::size_t lower = rank >= shift ? rank - shift : 0;
        const std::size_t upper = std::min(n - 1, rank + shift);
        slack = std::max({slack, kept[rank] - kept[lower], kept[upper] - kept[rank]});
    }
    std::printf("histogram loudness range: exact %.5f, histogram %.5f, bound %.5f LU\n", exactRange,
                measuredRange, 0.02 + slack);
    KEEL_CHECK(std::abs(measuredRange - exactRange) <= 0.02 + slack);
}

KEEL_TEST(dsp_loudness_hour_long_programme_keeps_its_memory_and_matches_exact_gating) {
    // One hour at 8 kHz, stereo, in hop-sized blocks: a level random walk over 57 LU with silent passages.
    base::NonRealtime nrt;
    constexpr double rate = 8000.0;
    constexpr std::uint32_t hops = 36000;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {rate, 2}));
    const std::uint32_t hop = meter.hopFrames();
    const std::size_t bytes = meter.memoryBytes();
    std::vector<float> left(hop);
    std::vector<float> right(hop);
    std::vector<double> blocks;
    std::vector<double> shortTerms;
    blocks.reserve(hops);
    shortTerms.reserve(hops);
    Lcg random;
    double level = -30.0;
    std::uint64_t sample = 0;
    std::uint32_t violations = 0;
    testing::RealtimeProbe::reset();
    {
        testing::RealtimeProbe probe;
        for (std::uint32_t h = 0; h < hops; ++h) {
            level = std::clamp(level + 3.0 * random.next(), -65.0, -8.0);
            const bool silent = random.next() > 0.94;
            const double amplitude = silent ? 0.0 : std::pow(10.0, level / 20.0);
            for (std::uint32_t i = 0; i < hop; ++i, ++sample) {
                // A 1 kHz tone is eight samples per period at 8 kHz.
                const double carrier = std::sin(2.0 * kPi * static_cast<double>(sample % 8) / 8.0);
                left[i] = static_cast<float>(amplitude * (0.8 * carrier + 0.3 * random.next()));
                right[i] = static_cast<float>(amplitude * (0.6 * carrier + 0.4 * random.next()));
            }
            const std::array<const float*, 2> channels{left.data(), right.data()};
            meter.process(channels.data(), hop);
            blocks.push_back(meter.momentary());
            shortTerms.push_back(meter.shortTerm());
        }
        violations = testing::RealtimeProbe::violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK_EQ(meter.memoryBytes(), bytes);
    KEEL_CHECK_EQ(meter.framesSinceReset(), std::uint64_t{hops} * hop);

    // BS.1770-5 equations (6) and (7) over every gating block, from the momentary loudness at each hop.
    std::vector<double> energies;
    for (const double lufs : blocks) {
        if (lufs > -70.0) {
            energies.push_back(energyOf(lufs));
        }
    }
    double sum = 0.0;
    for (const double e : energies) {
        sum += e;
    }
    const double threshold = sum / static_cast<double>(energies.size()) * 0.1;
    double gatedSum = 0.0;
    std::uint64_t gated = 0;
    std::uint64_t nearThreshold = 0;
    for (const double e : energies) {
        if (e > threshold) {
            gatedSum += e;
            ++gated;
        }
        if (std::abs(loudness(e) - loudness(threshold)) <= 0.01) {
            ++nearThreshold;
        }
    }
    const double exactIntegrated = loudness(gatedSum / static_cast<double>(gated));
    const double integratedBound =
        -10.0 * std::log10(1.0 - static_cast<double>(nearThreshold) / static_cast<double>(gated));

    // EBU Tech 3342 over every short-term value, with its percentile rounding.
    std::vector<double> kept;
    double rangeSum = 0.0;
    std::uint64_t rangeCount = 0;
    for (const double lufs : shortTerms) {
        if (lufs >= -70.0) {
            rangeSum += energyOf(lufs);
            ++rangeCount;
        }
    }
    const double rangeGate = loudness(rangeSum / static_cast<double>(rangeCount)) - 20.0;
    std::uint64_t nearGate = 0;
    for (const double lufs : shortTerms) {
        if (lufs >= -70.0 && lufs >= rangeGate) {
            kept.push_back(lufs);
        }
        if (std::abs(lufs - rangeGate) <= 0.01) {
            ++nearGate;
        }
    }
    std::sort(kept.begin(), kept.end());
    const std::size_t n = kept.size();
    const auto rankLow = static_cast<std::size_t>(std::round(static_cast<double>(n - 1) * 0.10 + 1.0)) - 1;
    const auto rankHigh = static_cast<std::size_t>(std::round(static_cast<double>(n - 1) * 0.95 + 1.0)) - 1;
    const double exactRange = kept[rankHigh] - kept[rankLow];
    double slack = 0.0;
    for (const std::size_t rank : {rankLow, rankHigh}) {
        const std::size_t lower = rank >= nearGate + 1 ? rank - nearGate - 1 : 0;
        const std::size_t upper = std::min(n - 1, rank + nearGate + 1);
        slack = std::max({slack, kept[rank] - kept[lower], kept[upper] - kept[rank]});
    }
    std::printf(
        "hour-long programme: I %.6f exact %.6f (bound %.2e LU), LRA %.5f exact %.5f (bound %.4f LU), "
        "%llu gated blocks, %zu bytes\n",
        meter.integrated(), exactIntegrated, integratedBound, meter.loudnessRange(), exactRange, 0.02 + slack,
        static_cast<unsigned long long>(gated), bytes);
    KEEL_CHECK(std::abs(meter.integrated() - exactIntegrated) <= integratedBound + 1e-9);
    KEEL_CHECK(std::abs(meter.loudnessRange() - exactRange) <= 0.02 + slack);
}

KEEL_TEST(dsp_loudness_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {48000.0, 6}));
    std::vector<std::vector<float>> buffers(6, std::vector<float>(512));
    std::vector<std::vector<double>> wide(6, std::vector<double>(512));
    std::array<const float*, 6> channels{};
    std::array<const double*, 6> wideChannels{};
    for (std::size_t c = 0; c < 6; ++c) {
        for (std::size_t i = 0; i < 512; ++i) {
            buffers[c][i] = static_cast<float>(0.2 * std::sin(0.05 * static_cast<double>(i * (c + 1))));
            wide[c][i] = static_cast<double>(buffers[c][i]);
        }
        channels[c] = buffers[c].data();
        wideChannels[c] = wide[c].data();
    }
    double sum = 0.0;
    std::uint32_t violations = 0;
    testing::RealtimeProbe::reset();
    {
        testing::RealtimeProbe probe;
        checkedResets(meter);
        for (int block = 0; block < 400; ++block) {
            if (block % 2 == 0) {
                checkedProcess(meter, channels.data(), 512);
            } else {
                checkedProcessWide(meter, wideChannels.data(), 512);
            }
            sum = checkedReadings(meter);
        }
        violations = testing::RealtimeProbe::violations();
    }
    KEEL_CHECK_EQ(violations, 0u);
    KEEL_CHECK(std::isfinite(sum));
}
