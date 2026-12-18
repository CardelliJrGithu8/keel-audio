#include <keel/dsp/loudness.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <vector>

using namespace keel;

// EBU Tech 3341 (2023) Table 1 minimum-requirement cases 1-6 and 9-14 and EBU Tech 3342 (2023) Table 1
// cases 1-4, each signal generated as the documents define it, with their tolerances. Cases 7 and 8 of
// Tech 3341 and 5 and 6 of Tech 3342 are recorded programmes the documents do not define as signals.

namespace {

constexpr double kPi = std::numbers::pi;
constexpr double kRate = 48000.0;
constexpr double kSilence = -std::numeric_limits<double>::infinity();

struct Segment {
    double seconds;
    double levelDb; ///< per-channel peak level in dBFS
};

// A 1 kHz tone whose peak level follows the segments. The phase runs on through the segments; every
// duration in the documents is a whole number of periods at 48 kHz, so level changes fall on zero crossings.
std::vector<float> tone(const std::vector<Segment>& segments, std::size_t start = 0) {
    std::vector<float> samples;
    std::size_t n = start;
    for (const Segment& segment : segments) {
        const double amplitude = segment.levelDb == kSilence ? 0.0 : std::pow(10.0, segment.levelDb / 20.0);
        const auto count = static_cast<std::size_t>(std::llround(segment.seconds * kRate));
        for (std::size_t i = 0; i < count; ++i, ++n) {
            samples.push_back(
                static_cast<float>(amplitude * std::sin(2.0 * kPi * static_cast<double>(n % 48) / 48.0)));
        }
    }
    return samples;
}

std::vector<Segment> repeat(const std::vector<Segment>& pattern, int times) {
    std::vector<Segment> result;
    for (int i = 0; i < times; ++i) {
        result.insert(result.end(), pattern.begin(), pattern.end());
    }
    return result;
}

// Feeds a mono signal to every channel of the meter in blocks, calling back with the frames processed.
template <class Callback>
void feed(dsp::LoudnessMeter& meter, const std::vector<float>& signal, std::uint32_t block,
          Callback&& callback) {
    std::vector<const float*> channels(meter.channels());
    for (std::size_t offset = 0; offset < signal.size(); offset += block) {
        const auto frames = static_cast<std::uint32_t>(std::min<std::size_t>(block, signal.size() - offset));
        std::fill(channels.begin(), channels.end(), signal.data() + offset);
        meter.process(channels.data(), frames);
        callback(offset + frames);
    }
}

void feed(dsp::LoudnessMeter& meter, const std::vector<float>& signal) {
    feed(meter, signal, 4096, [](std::size_t) {});
}

bool near(double value, double expected, double tolerance) {
    return std::abs(value - expected) <= tolerance;
}

} // namespace

KEEL_TEST(dsp_loudness_ebu_tech_3341_cases_1_to_6) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {kRate, 2}));
    struct Case {
        int id;
        std::vector<Segment> segments;
        bool liveMeasures;
    };
    const std::vector<Case> cases = {
        {1, {{20.0, -23.0}}, true},
        {2, {{20.0, -33.0}}, true},
        {3, {{10.0, -36.0}, {60.0, -23.0}, {10.0, -36.0}}, false},
        {4, {{10.0, -72.0}, {10.0, -36.0}, {60.0, -23.0}, {10.0, -36.0}, {10.0, -72.0}}, false},
        {5, {{20.0, -26.0}, {20.1, -20.0}, {20.0, -26.0}}, false},
    };
    for (const Case& c : cases) {
        const double expected = c.id == 2 ? -33.0 : -23.0;
        meter.reset();
        feed(meter, tone(c.segments));
        const dsp::LoudnessReadings r = meter.readings();
        std::printf("Tech 3341 case %d: M %.3f S %.3f I %.3f LUFS (expected %.1f +-0.1)\n", c.id, r.momentary,
                    r.shortTerm, r.integrated, expected);
        KEEL_CHECK(near(r.integrated, expected, 0.1));
        if (c.liveMeasures) {
            KEEL_CHECK(near(r.momentary, expected, 0.1));
            KEEL_CHECK(near(r.shortTerm, expected, 0.1));
        }
    }

    // Case 6: 5.0 channels, L and R at -28 dBFS, C at -24, Ls and Rs at -30, surrounds weighted 1.41.
    dsp::LoudnessMeter surround;
    KEEL_REQUIRE(surround.prepare(nrt, {kRate, 5}));
    surround.setChannelWeight(3, 1.41);
    surround.setChannelWeight(4, 1.41);
    const std::vector<float> front = tone({{20.0, -28.0}});
    const std::vector<float> centre = tone({{20.0, -24.0}});
    const std::vector<float> rear = tone({{20.0, -30.0}});
    for (std::size_t offset = 0; offset < front.size(); offset += 4096) {
        const auto frames = static_cast<std::uint32_t>(std::min<std::size_t>(4096, front.size() - offset));
        const std::array<const float*, 5> channels{front.data() + offset, front.data() + offset,
                                                   centre.data() + offset, rear.data() + offset,
                                                   rear.data() + offset};
        surround.process(channels.data(), frames);
    }
    std::printf("Tech 3341 case 6: I %.3f LUFS (expected -23.0 +-0.1)\n", surround.integrated());
    KEEL_CHECK(near(surround.integrated(), -23.0, 0.1));
}

KEEL_TEST(dsp_loudness_ebu_tech_3341_short_term_cases_9_to_11) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {kRate, 2}));

    // Case 9: S = -23.0 +-0.1, constant after 3 s. Read at every 10 ms slice.
    double worst = 0.0;
    feed(meter, tone(repeat({{1.34, -20.0}, {1.66, -30.0}}, 5)), 480, [&](std::size_t frames) {
        if (frames >= 3 * 48000) {
            worst = std::max(worst, std::abs(meter.shortTerm() + 23.0));
        }
    });
    std::printf("Tech 3341 case 9: worst |S + 23| after 3 s %.4f LU\n", worst);
    KEEL_CHECK(worst <= 0.1);

    // Case 10 (file-based): 20 files, (i * 0.15 s silence; 3 s at -23 dBFS; 1 s silence), max S = -23.0
    // +-0.1.
    worst = 0.0;
    for (int i = 0; i < 20; ++i) {
        meter.reset();
        feed(meter, tone({{0.15 * i, kSilence}, {3.0, -23.0}, {1.0, kSilence}}));
        worst = std::max(worst, std::abs(meter.maxShortTerm() + 23.0));
    }
    std::printf("Tech 3341 case 10: worst |max S + 23| %.4f LU\n", worst);
    KEEL_CHECK(worst <= 0.1);

    // Case 11 (live): one signal, (i * 0.15 s silence; 3 s at -38 + i dBFS; 3 - i * 0.15 s silence),
    // successive max S = -38 + i +-0.1.
    meter.reset();
    worst = 0.0;
    std::size_t position = 0;
    for (int i = 0; i < 20; ++i) {
        const std::vector<float> segment =
            tone({{0.15 * i, kSilence}, {3.0, -38.0 + i}, {3.0 - 0.15 * i, kSilence}}, position);
        position += segment.size();
        feed(meter, segment);
        worst = std::max(worst, std::abs(meter.maxShortTerm() - (-38.0 + i)));
    }
    std::printf("Tech 3341 case 11: worst |max S - expected| %.4f LU\n", worst);
    KEEL_CHECK(worst <= 0.1);
}

KEEL_TEST(dsp_loudness_ebu_tech_3341_momentary_cases_12_to_14) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {kRate, 2}));

    // Case 12: M = -23.0 +-0.1, constant after 1 s.
    double worst = 0.0;
    feed(meter, tone(repeat({{0.18, -20.0}, {0.22, -30.0}}, 25)), 480, [&](std::size_t frames) {
        if (frames >= 48000) {
            worst = std::max(worst, std::abs(meter.momentary() + 23.0));
        }
    });
    std::printf("Tech 3341 case 12: worst |M + 23| after 1 s %.4f LU\n", worst);
    KEEL_CHECK(worst <= 0.1);

    // Case 13 (file-based): (i * 20 ms silence; 400 ms at -23 dBFS; 1 s silence), max M = -23.0 +-0.1.
    worst = 0.0;
    for (int i = 0; i < 20; ++i) {
        meter.reset();
        feed(meter, tone({{0.02 * i, kSilence}, {0.4, -23.0}, {1.0, kSilence}}));
        worst = std::max(worst, std::abs(meter.maxMomentary() + 23.0));
    }
    std::printf("Tech 3341 case 13: worst |max M + 23| %.4f LU\n", worst);
    KEEL_CHECK(worst <= 0.1);

    // Case 14 (live): (i * 20 ms silence; 400 ms at -38 + i dBFS; 400 - i * 20 ms silence), successive max M.
    meter.reset();
    worst = 0.0;
    std::size_t position = 0;
    for (int i = 0; i < 20; ++i) {
        const std::vector<float> segment =
            tone({{0.02 * i, kSilence}, {0.4, -38.0 + i}, {0.4 - 0.02 * i, kSilence}}, position);
        position += segment.size();
        feed(meter, segment);
        worst = std::max(worst, std::abs(meter.maxMomentary() - (-38.0 + i)));
    }
    std::printf("Tech 3341 case 14: worst |max M - expected| %.4f LU\n", worst);
    KEEL_CHECK(worst <= 0.1);
}

KEEL_TEST(dsp_loudness_ebu_tech_3342_loudness_range_cases_1_to_4) {
    base::NonRealtime nrt;
    dsp::LoudnessMeter meter;
    KEEL_REQUIRE(meter.prepare(nrt, {kRate, 2}));
    struct Case {
        int id;
        std::vector<Segment> segments;
        double expected;
    };
    const std::vector<Case> cases = {
        {1, {{20.0, -20.0}, {20.0, -30.0}}, 10.0},
        {2, {{20.0, -20.0}, {20.0, -15.0}}, 5.0},
        {3, {{20.0, -40.0}, {20.0, -20.0}}, 20.0},
        {4, {{20.0, -50.0}, {20.0, -35.0}, {20.0, -20.0}, {20.0, -35.0}, {20.0, -50.0}}, 15.0},
    };
    for (const Case& c : cases) {
        // The documents state the result holds when the signal repeats, so measure it once and twice.
        for (const int times : {1, 2}) {
            meter.reset();
            feed(meter, tone(repeat(c.segments, times)));
            std::printf("Tech 3342 case %d x%d: LRA %.3f LU (expected %.0f +-1)\n", c.id, times,
                        meter.loudnessRange(), c.expected);
            KEEL_CHECK(near(meter.loudnessRange(), c.expected, 1.0));
        }
    }
}

KEEL_TEST(dsp_loudness_readings_agree_across_sample_rates) {
    // The same continuous stereo programme sampled at 44.1, 48, 96 and 192 kHz: tones from 45 Hz to 15 kHz
    // under triangular envelopes that move each by 19 dB, with a silent passage entered and left through
    // 50 ms raised-cosine fades (an abrupt switch would put a rate-dependent single-sample edge into the
    // windows). The readings at identical instants (every 100 ms hop) must agree within 0.1 LU with the
    // 48 kHz ones.
    base::NonRealtime nrt;
    constexpr double seconds = 20.0;
    const std::array<double, 4> frequencies = {45.0, 700.0, 4000.0, 15000.0};
    const auto gate = [](double t) {
        if (t <= 11.0 || t >= 13.0) {
            return 1.0;
        }
        if (t < 11.05) {
            return 0.5 + 0.5 * std::cos(kPi * (t - 11.0) / 0.05);
        }
        if (t > 12.95) {
            return 0.5 - 0.5 * std::cos(kPi * (t - 12.95) / 0.05);
        }
        return 0.0;
    };
    struct Run {
        std::vector<double> momentary;
        std::vector<double> shortTerm;
        dsp::LoudnessReadings final;
    };
    const auto measure = [&](double rate) {
        const auto frames = static_cast<std::size_t>(seconds * rate);
        std::vector<float> left(frames);
        std::vector<float> right(frames);
        for (std::size_t n = 0; n < frames; ++n) {
            const double t = static_cast<double>(n) / rate;
            double l = 0.0;
            double r = 0.0;
            for (std::size_t k = 0; k < frequencies.size(); ++k) {
                const double cycle =
                    t * (0.05 + 0.03 * static_cast<double>(k)) + 0.25 * static_cast<double>(k);
                const double triangle = 2.0 * std::abs(cycle - std::floor(cycle) - 0.5);
                const double gain = gate(t) * 0.08 * (0.1 + 0.9 * triangle);
                l += gain * std::sin(2.0 * kPi * frequencies[k] * t);
                r += gain * std::sin(2.0 * kPi * frequencies[k] * t + 0.7 * static_cast<double>(k + 1));
            }
            left[n] = static_cast<float>(l);
            right[n] = static_cast<float>(r);
        }
        dsp::LoudnessMeter meter;
        Run run;
        if (!meter.prepare(nrt, {rate, 2})) {
            return run;
        }
        const std::uint32_t hop = meter.hopFrames();
        for (std::size_t offset = 0; offset + hop <= frames; offset += hop) {
            const std::array<const float*, 2> channels{left.data() + offset, right.data() + offset};
            meter.process(channels.data(), hop);
            run.momentary.push_back(meter.momentary());
            run.shortTerm.push_back(meter.shortTerm());
        }
        run.final = meter.readings();
        return run;
    };
    const Run reference = measure(48000.0);
    KEEL_REQUIRE(reference.momentary.size() == 200);
    for (const double rate : {44100.0, 96000.0, 192000.0}) {
        const Run run = measure(rate);
        KEEL_REQUIRE(run.momentary.size() == reference.momentary.size());
        double worstMomentary = 0.0;
        double worstShortTerm = 0.0;
        for (std::size_t i = 0; i < run.momentary.size(); ++i) {
            if (reference.momentary[i] > -70.0) {
                worstMomentary =
                    std::max(worstMomentary, std::abs(run.momentary[i] - reference.momentary[i]));
            }
            if (reference.shortTerm[i] > -70.0) {
                worstShortTerm =
                    std::max(worstShortTerm, std::abs(run.shortTerm[i] - reference.shortTerm[i]));
            }
        }
        const double integrated = std::abs(run.final.integrated - reference.final.integrated);
        const double range = std::abs(run.final.loudnessRange - reference.final.loudnessRange);
        const double maxima = std::max(std::abs(run.final.maxMomentary - reference.final.maxMomentary),
                                       std::abs(run.final.maxShortTerm - reference.final.maxShortTerm));
        std::printf("%.0f Hz against 48 kHz: M %.4f S %.4f I %.4f LRA %.4f maxima %.4f LU (I %.3f LUFS, LRA "
                    "%.3f LU)\n",
                    rate, worstMomentary, worstShortTerm, integrated, range, maxima, run.final.integrated,
                    run.final.loudnessRange);
        KEEL_CHECK(worstMomentary <= 0.1 && worstShortTerm <= 0.1 && integrated <= 0.1 && range <= 0.1 &&
                   maxima <= 0.1);
    }
}
