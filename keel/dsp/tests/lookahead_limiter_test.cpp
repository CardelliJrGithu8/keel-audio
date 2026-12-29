#include <keel/dsp/conversions.hpp>
#include <keel/dsp/level_detector.hpp>
#include <keel/dsp/lookahead_limiter.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/dsp/true_peak.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>
#include <string>
#include <vector>

using namespace keel;

namespace {

using Limiter = dsp::LookaheadLimiter;
using Settings = dsp::LookaheadLimiterSettings;
using Config = dsp::LookaheadLimiterConfig;
using Detection = dsp::LimiterDetection;
using Link = dsp::ChannelLink;
using Signal = std::vector<std::vector<float>>; // [channel][frame]

Config limiterConfig(double rate, std::uint32_t channels, double lookahead, Detection detection) {
    Config config;
    config.sampleRate = rate;
    config.channels = channels;
    config.lookaheadSeconds = lookahead;
    config.detection = detection;
    return config;
}

Signal silence(std::size_t channels, std::size_t frames) {
    return Signal(channels, std::vector<float>(frames, 0.0f));
}

struct Change {
    std::uint64_t frame;
    Settings settings;
};

enum class Aliasing : std::uint8_t { None, InPlace, Crossed };

// Processes `input` in blocks cycling through `plan` (zero-frame calls included), splitting blocks at
// every change so each setSettings() lands on the same absolute frame whatever the plan. InPlace writes
// each output over its own input; Crossed writes output c over input channels - 1 - c.
Signal render(Limiter& limiter, const Signal& input, std::span<const std::uint32_t> plan,
              std::span<const Change> changes = {}, Aliasing aliasing = Aliasing::None) {
    const std::size_t channels = input.size();
    const std::size_t total = input[0].size();
    Signal buffers = aliasing == Aliasing::None ? silence(channels, total) : input;
    std::array<const float*, Limiter::kMaxChannels> in{};
    std::array<float*, Limiter::kMaxChannels> out{};
    std::size_t frame = 0;
    std::size_t block = 0;
    std::size_t change = 0;
    while (frame < total) {
        while (change < changes.size() && changes[change].frame <= frame) {
            limiter.setSettings(changes[change].settings);
            ++change;
        }
        const std::size_t limit =
            change < changes.size() ? std::min<std::size_t>(total, changes[change].frame) : total;
        const auto frames =
            static_cast<std::uint32_t>(std::min<std::size_t>(plan[block++ % plan.size()], limit - frame));
        for (std::size_t c = 0; c < channels; ++c) {
            const std::size_t target = aliasing == Aliasing::Crossed ? channels - 1 - c : c;
            in[c] = aliasing == Aliasing::None ? input[c].data() + frame : buffers[c].data() + frame;
            out[c] = buffers[target].data() + frame;
        }
        limiter.process(in.data(), out.data(), frames);
        frame += frames;
    }
    if (aliasing == Aliasing::Crossed) {
        std::reverse(buffers.begin(), buffers.end());
    }
    return buffers;
}

Signal render(Limiter& limiter, const Signal& input, std::uint32_t block = 512) {
    const std::uint32_t plan[] = {block};
    return render(limiter, input, plan);
}

// The families the guarantee is tested on, two channels each (different content per channel), all
// reaching well above a 0 dBFS ceiling.
enum class Family : std::uint8_t { NearNyquist, Square, Bursts, ClippedNoise, Steps, Impulses, NyquistJumps };

const char* familyName(Family family) {
    switch (family) {
    case Family::NearNyquist:
        return "sines near Nyquist";
    case Family::Square:
        return "square waves";
    case Family::Bursts:
        return "bursts";
    case Family::ClippedNoise:
        return "clipped noise";
    case Family::Steps:
        return "steps";
    case Family::Impulses:
        return "impulses";
    default:
        return "Nyquist jumps";
    }
}

Signal family(Family which, double rate, std::size_t frames, std::uint64_t seed) {
    Signal signal = silence(2, frames);
    dsp::Pcg32 rng(seed, 17);
    const auto tone = [&](std::size_t n, double hz, double amplitude, double phase) {
        return static_cast<float>(
            amplitude * std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(n) / rate + phase));
    };
    for (std::size_t c = 0; c < 2; ++c) {
        const dsp::WhiteNoise noise(seed, static_cast<std::uint32_t>(c));
        std::size_t segmentEnd = 0;
        float level = 0.0f;
        for (std::size_t n = 0; n < frames; ++n) {
            const double t = static_cast<double>(n) / rate;
            switch (which) {
            case Family::NearNyquist: {
                // Four near-Nyquist tones in turn, 0.1 s each, 3 to 12 dB over.
                const std::size_t part = static_cast<std::size_t>(t / 0.1) % 4;
                const std::array<double, 4> ratios{0.499, 0.49, 0.45, 0.4};
                signal[c][n] = tone(n, ratios[part] * rate, 1.4 + 0.9 * static_cast<double>(part + c),
                                    0.3 + static_cast<double>(c));
                break;
            }
            case Family::Square: {
                const double hz = c == 0 ? rate / 8.0 : 97.0;
                const double phase = std::fmod(t * hz, 1.0);
                signal[c][n] = phase < 0.5 ? 3.0f : -3.0f;
                break;
            }
            case Family::Bursts: {
                const bool on = std::fmod(t + 0.013 * static_cast<double>(c), 0.23) < 0.04;
                signal[c][n] = on ? tone(n, 997.0 + 300.0 * static_cast<double>(c), 10.0, 0.0)
                                  : 0.01f * noise.at(static_cast<std::int64_t>(n));
                break;
            }
            case Family::ClippedNoise: {
                const float x = 8.0f * noise.at(static_cast<std::int64_t>(n));
                signal[c][n] = std::clamp(x, -5.0f, 5.0f);
                break;
            }
            case Family::Steps: {
                if (n >= segmentEnd) {
                    segmentEnd = n + 1 + rng.next() % 400;
                    const float db = -20.0f + 50.0f * rng.unit();
                    level = static_cast<float>(dsp::exactDbToGain(static_cast<double>(db))) *
                            ((rng.next() & 1u) != 0 ? -1.0f : 1.0f);
                }
                signal[c][n] = level;
                break;
            }
            case Family::Impulses: {
                signal[c][n] = (rng.next() % 97) == 0 ? 1000.0f * (2.0f * rng.unit() - 1.0f)
                                                      : 0.3f * noise.at(static_cast<std::int64_t>(n));
                break;
            }
            default: {
                // A carrier 0.0005 fs below Nyquist whose level jumps 26 dB up or down every 50 to 500
                // samples.
                if (n >= segmentEnd) {
                    segmentEnd = n + 50 + rng.next() % 451;
                    level = level > 1.0f ? 0.5f : 10.0f;
                }
                signal[c][n] =
                    tone(n, 0.4995 * rate, static_cast<double>(level), 1.1 * static_cast<double>(c));
                break;
            }
            }
        }
    }
    return signal;
}

// Output samples whose magnitude exceeds the limiter's ceiling, and the largest magnitude over it.
struct Excess {
    std::size_t violations = 0;
    double largest = 0.0; ///< largest |y| / ceiling
};

Excess measureExcess(const Signal& output, double ceiling) {
    Excess excess;
    for (const std::vector<float>& channel : output) {
        for (const float y : channel) {
            const double magnitude = std::fabs(static_cast<double>(y));
            excess.violations += magnitude > ceiling ? 1 : 0;
            excess.largest = std::max(excess.largest, magnitude / ceiling);
        }
    }
    return excess;
}

} // namespace

KEEL_TEST(dsp_lookahead_limiter_no_output_sample_exceeds_the_ceiling) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::size_t violations = 0;
    std::size_t runs = 0;
    double closest = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
            for (const double lookahead : {0.001, 0.005}) {
                Limiter limiter;
                KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(rate, 2, lookahead, detection)));
                for (const Family which :
                     {Family::NearNyquist, Family::Square, Family::Bursts, Family::ClippedNoise,
                      Family::Steps, Family::Impulses, Family::NyquistJumps}) {
                    Excess worst;
                    for (const Link link : {Link::Off, Link::Max}) {
                        for (const float ceilingDb : {-0.1f, -6.0f}) {
                            Settings settings;
                            settings.ceilingDb = ceilingDb;
                            settings.releaseSeconds = link == Link::Off ? 0.02f : 0.0f;
                            settings.link = link;
                            limiter.setSettings(settings);
                            limiter.reset();
                            const Signal output = render(
                                limiter, family(which, rate, static_cast<std::size_t>(0.45 * rate), 5 + runs),
                                256);
                            const Excess excess = measureExcess(output, limiter.ceilingGain());
                            worst.violations += excess.violations;
                            worst.largest = std::max(worst.largest, excess.largest);
                            ++runs;
                        }
                    }
                    violations += worst.violations;
                    closest = std::max(closest, worst.largest);
                    std::printf("%6.0f Hz %s %.0f ms, %-18s: %zu samples over, largest |y| / ceiling %.9f\n",
                                rate, detection == Detection::SamplePeak ? "sample-peak" : "true-peak  ",
                                1000.0 * lookahead, familyName(which), worst.violations, worst.largest);
                    // A sample-peak limiter must reach the ceiling, not merely stay far below it. (In
                    // true-peak mode square waves and clipped noise keep their samples lower: their
                    // oversampled points reach the ceiling first.)
                    KEEL_CHECK(detection == Detection::TruePeak || worst.largest >= 0.9);
                }
            }
        }
    }
    std::printf(
        "sample-peak guarantee: %zu renders, %zu samples over the ceiling, largest |y| / ceiling %.9f\n",
        runs, violations, closest);
    KEEL_CHECK_EQ(violations, std::size_t{0});
}

namespace {

// The output's largest oversampled point as an independent TruePeakDetector reads it, over the ceiling.
double truePeakOverDb(const Signal& output, double rate, double ceiling) {
    const base::NonRealtime nrt;
    dsp::TruePeakDetector<float> meter;
    static_cast<void>(meter.prepare(nrt, rate, static_cast<std::uint32_t>(output.size())));
    float peak = 0.0f;
    for (std::uint32_t c = 0; c < output.size(); ++c) {
        peak =
            std::max(peak, meter.process(c, output[c].data(), static_cast<std::uint32_t>(output[c].size())));
    }
    return 20.0 * std::log10(static_cast<double>(peak) / ceiling);
}

// The first-order bound of docs/DYNAMICS.md section 9: around a point with no headroom, a gain moving at a
// relative rate sigma per sample adds at most sigma C of the ceiling to an oversampled point, where C is
// the largest sum over an interpolator row of |weight| times the tap's distance from the point (the
// response to a Nyquist-rate alternation weighted by that distance). The relative rate is at most
// 1 / (L + 1) for a lookahead of L frames.
double interpolatorConstant(std::uint32_t factor) {
    constexpr std::uint32_t kTaps = dsp::TruePeakDetector<float>::kTapsPerPhase;
    std::vector<double> rows(3 * kTaps);
    dsp::detail::designTruePeakRows(factor, kTaps, dsp::detail::kTruePeakKaiserBeta, rows.data());
    double largest = 0.0;
    for (std::uint32_t point = 1; point < factor; ++point) {
        const double fraction = static_cast<double>(point) / static_cast<double>(factor);
        double sum = 0.0;
        for (std::uint32_t tap = 0; tap < kTaps; ++tap) {
            const double distance = static_cast<double>(tap) - static_cast<double>(kTaps / 2 - 1) - fraction;
            sum += std::fabs(rows[(point - 1) * kTaps + tap]) * std::fabs(distance);
        }
        largest = std::max(largest, sum);
    }
    return largest;
}

double declaredOvershootDb(double rate, std::uint32_t lookahead) {
    const std::uint32_t factor = dsp::detail::truePeakFactor(rate);
    if (factor == 1) {
        return 0.0;
    }
    return 20.0 * std::log10(1.0 + interpolatorConstant(factor) / static_cast<double>(lookahead + 1));
}

} // namespace

KEEL_TEST(dsp_lookahead_limiter_true_peak_overshoot_stays_within_the_derived_bound) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::printf("interpolator constant C: %.4f at 4x, %.4f at 2x\n", interpolatorConstant(4),
                interpolatorConstant(2));
    std::uint64_t seed = 900;
    std::size_t outside = 0;
    for (const Detection detection : {Detection::TruePeak, Detection::SamplePeak}) {
        for (const double rate : {44100.0, 48000.0, 96000.0}) {
            for (const double lookahead : {0.001, 0.005, 0.02}) {
                if (detection == Detection::SamplePeak && lookahead != 0.005) {
                    continue;
                }
                Limiter limiter;
                KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(rate, 2, lookahead, detection)));
                const double bound = declaredOvershootDb(rate, limiter.lookaheadFrames());
                std::string line;
                double worst = -100.0;
                for (const Family which :
                     {Family::NearNyquist, Family::Square, Family::Bursts, Family::ClippedNoise,
                      Family::Steps, Family::Impulses, Family::NyquistJumps}) {
                    double familyWorst = -100.0;
                    for (const float release : {0.0f, 0.05f}) {
                        Settings settings;
                        settings.ceilingDb = -1.0f;
                        settings.releaseSeconds = release;
                        limiter.setSettings(settings);
                        limiter.reset();
                        const Signal output = render(
                            limiter, family(which, rate, static_cast<std::size_t>(0.45 * rate), seed++), 256);
                        familyWorst =
                            std::max(familyWorst, truePeakOverDb(output, rate, limiter.ceilingGain()));
                    }
                    char text[32];
                    std::snprintf(text, sizeof(text), " %+.3f", familyWorst);
                    line += text;
                    worst = std::max(worst, familyWorst);
                }
                std::printf(
                    "%s %6.0f Hz %2.0f ms: true peak over the ceiling (dB) per family%s; worst %+.3f, "
                    "derived bound %.3f\n",
                    detection == Detection::SamplePeak ? "sample-peak" : "true-peak  ", rate,
                    1000.0 * lookahead, line.c_str(), worst, bound);
                if (detection == Detection::TruePeak) {
                    outside += worst <= bound ? 0 : 1;
                } else {
                    // A sample-peak limiter is not a true-peak limiter: these families overshoot by decibels.
                    KEEL_CHECK(worst > 3.0);
                }
            }
        }
    }
    KEEL_CHECK_EQ(outside, std::size_t{0});
}

KEEL_TEST(dsp_lookahead_limiter_impulse_lands_at_the_reported_latency) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::size_t misplaced = 0;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0}) {
            for (const double lookahead : {0.001, 0.005, 0.1}) {
                Limiter limiter;
                KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(rate, 2, lookahead, detection)));
                const auto frames = static_cast<std::uint32_t>(lookahead * rate + 0.5);
                const std::uint32_t detector = detection == Detection::TruePeak && rate < 176400.0 ? 24u : 0u;
                KEEL_CHECK_EQ(limiter.lookaheadFrames(), frames);
                KEEL_CHECK_EQ(limiter.detectorLatency(), detector);
                KEEL_CHECK_EQ(limiter.latency(), frames + detector);
                Signal impulse = silence(2, limiter.latency() + 1000);
                impulse[0][300] = 0.5f;
                impulse[1][301] = -0.25f;
                const Signal output = render(limiter, impulse, 100);
                for (std::size_t n = 0; n < output[0].size(); ++n) {
                    misplaced += output[0][n] == (n == 300 + limiter.latency() ? 0.5f : 0.0f) ? 0u : 1u;
                    misplaced += output[1][n] == (n == 301 + limiter.latency() ? -0.25f : 0.0f) ? 0u : 1u;
                }
            }
        }
    }
    KEEL_CHECK_EQ(misplaced, std::size_t{0});
}

KEEL_TEST(dsp_lookahead_limiter_silence_gives_zeros_and_material_under_the_ceiling_passes_bit_exactly) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::size_t mismatches = 0;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        for (const Link link : {Link::Off, Link::Max}) {
            Limiter limiter;
            KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(48000.0, 2, 0.003, detection)));
            Settings settings;
            settings.ceilingDb = -1.0f;
            settings.link = link;
            limiter.setSettings(settings);
            limiter.reset();
            const Signal zeros = render(limiter, silence(2, 48000));
            KEEL_CHECK(zeros == silence(2, 48000));
            KEEL_CHECK_EQ(limiter.reduction().blockMaxDb, 0.0f);

            // A 997 Hz tone at -3 dBFS and noise at -20 dBFS: sample and true peaks both below -1 dB.
            limiter.reset();
            Signal input = silence(2, 48000);
            const dsp::WhiteNoise noise(3, 0);
            for (std::size_t n = 0; n < input[0].size(); ++n) {
                input[0][n] = 0.7071f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 997.0 *
                                                                    static_cast<double>(n) / 48000.0));
                input[1][n] = 0.1f * noise.at(static_cast<std::int64_t>(n));
            }
            const Signal output = render(limiter, input, 333);
            const std::uint32_t latency = limiter.latency();
            for (std::size_t c = 0; c < 2; ++c) {
                for (std::size_t n = 0; n < output[c].size(); ++n) {
                    mismatches += output[c][n] == (n < latency ? 0.0f : input[c][n - latency]) ? 0u : 1u;
                }
            }
            KEEL_CHECK_EQ(limiter.reduction().blockMaxDb, 0.0f);
        }
    }
    KEEL_CHECK_EQ(mismatches, std::size_t{0});
}

namespace {

// The gain path of docs/DYNAMICS.md section 9 in double with exact logarithms, for one channel whose
// required gain is `loud` before frame `quietFrom` and 1 after it: the gain applied to each output frame.
std::vector<double> modelGains(double loud, std::uint32_t quietFrom, std::uint32_t lookahead, double keep,
                               std::size_t frames, bool logDomainRelease) {
    const std::size_t box = lookahead + 1;
    std::vector<double> held;
    std::vector<double> gains;
    double attenuation = 0.0;
    double linear = 1.0;
    for (std::size_t i = 0; i < frames + lookahead; ++i) {
        // The minimum over [i - lookahead, i]: loud while any loud frame is inside.
        const double hold = i < static_cast<std::size_t>(quietFrom) + lookahead ? loud : 1.0;
        double h = hold;
        if (logDomainRelease) {
            const double wanted = -std::log2(hold);
            attenuation *= keep;
            if (wanted >= attenuation) {
                attenuation = wanted;
            } else if (attenuation < Limiter::kReleaseSnapLog2) {
                attenuation = 0.0;
            } else {
                h = std::min(hold, std::pow(2.0, -attenuation));
            }
        } else {
            linear = std::min(hold, 1.0 - (1.0 - linear) * keep);
            h = linear;
        }
        held.push_back(h);
        if (i >= lookahead) {
            double sum = 0.0;
            for (std::size_t k = i + 1 - box; k <= i; ++k) {
                sum += held[k];
            }
            gains.push_back(sum / static_cast<double>(box));
        }
    }
    return gains;
}

// Frames after `from` until the attenuation in dB falls to 1/e of its value at `from - 1`, interpolated.
double recoveryFrames(const std::vector<double>& gains, std::size_t from) {
    const double start = -20.0 * std::log10(gains[from - 1]);
    const double target = start / std::numbers::e;
    double previous = start;
    for (std::size_t k = from; k < gains.size(); ++k) {
        const double now = -20.0 * std::log10(gains[k]);
        if (now <= target) {
            return static_cast<double>(k - from) + (previous - target) / (previous - now);
        }
        previous = now;
    }
    return -1.0;
}

} // namespace

KEEL_TEST(
    dsp_lookahead_limiter_release_recovers_63_percent_of_the_decibels_at_its_time_constant_from_any_depth) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    double worstModelDb = 0.0;
    double worstSpread = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const float release : {0.05f, 0.2f}) {
            Limiter limiter;
            KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(rate, 1, 0.005, Detection::SamplePeak)));
            Settings settings;
            settings.ceilingDb = 0.0f;
            settings.releaseSeconds = release;
            const std::uint32_t lookahead = limiter.lookaheadFrames();
            const double keep = 1.0 - dsp::detail::ballisticStep(static_cast<double>(release), rate);
            const auto quietFrom = static_cast<std::uint32_t>(0.25 * rate);
            const std::size_t frames = quietFrom + static_cast<std::size_t>(1.5 * rate);
            std::array<double, 3> measuredTimes{};
            std::string linearTimes;
            std::size_t index = 0;
            for (const double depth : {6.0, 20.0, 40.0}) {
                const auto level = static_cast<float>(dsp::exactDbToGain(depth));
                Signal input = silence(1, frames + lookahead);
                std::fill(input[0].begin(), input[0].begin() + quietFrom, level);
                std::fill(input[0].begin() + quietFrom, input[0].end(), 0.5f);
                limiter.setSettings(settings);
                limiter.reset();
                const Signal output = render(limiter, input, 512);
                std::vector<double> measured;
                for (std::size_t k = 0; k < frames; ++k) {
                    measured.push_back(static_cast<double>(output[0][k + lookahead]) /
                                       static_cast<double>(input[0][k]));
                }
                const auto aim = static_cast<float>(1.0 * Limiter::kCeilingMargin);
                const auto loud = static_cast<double>(aim / level);
                const std::vector<double> model = modelGains(loud, quietFrom, lookahead, keep, frames, true);
                for (std::size_t k = quietFrom / 2; k < frames; ++k) {
                    worstModelDb =
                        std::max(worstModelDb, std::fabs(20.0 * std::log10(measured[k] / model[k])));
                }
                measuredTimes[index++] = recoveryFrames(measured, quietFrom);
                const double linear =
                    recoveryFrames(modelGains(loud, quietFrom, lookahead, keep, frames, false), quietFrom);
                char text[64];
                std::snprintf(text, sizeof(text), " %.2f ms", 1000.0 * linear / rate);
                linearTimes += text;
            }
            const double expected =
                static_cast<double>(release) * rate + 0.5 * static_cast<double>(lookahead);
            std::printf(
                "release %.2f s at %6.0f Hz: 63 %% of 6 / 20 / 40 dB recovered in %.3f / %.3f / %.3f ms "
                "(tau + half the average: %.3f ms); a linear-gain release would take%s\n",
                static_cast<double>(release), rate, 1000.0 * measuredTimes[0] / rate,
                1000.0 * measuredTimes[1] / rate, 1000.0 * measuredTimes[2] / rate, 1000.0 * expected / rate,
                linearTimes.c_str());
            for (const double time : measuredTimes) {
                worstSpread = std::max(worstSpread, std::fabs(time - expected));
            }
        }
    }
    std::printf(
        "release: worst difference from the exact double model %.3e dB; worst 63 %% time off tau + half "
        "the average %.3f samples\n",
        worstModelDb, worstSpread);
    KEEL_CHECK(worstModelDb <= 1.0e-4);
    KEEL_CHECK(worstSpread <= 2.0);
}

KEEL_TEST(dsp_lookahead_limiter_output_is_bit_identical_for_every_block_partition) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 44100.0;
    Settings initial;
    initial.ceilingDb = -3.0f;
    initial.releaseSeconds = 0.03f;
    Settings a = initial;
    a.link = Link::Off;
    a.ceilingDb = -9.0f;
    Settings b = a;
    b.releaseSeconds = 0.0f;
    b.link = Link::Max;
    Settings c = b;
    c.ceilingDb = 0.0f;
    c.releaseSeconds = 0.4f;
    const std::array<Change, 4> changes{{{9001, a}, {30000, b}, {30017, c}, {61111, initial}}};
    Signal input = family(Family::Bursts, kRate, 2 * 44100, 71);
    const Signal clipped = family(Family::ClippedNoise, kRate, 2 * 44100, 72);
    for (std::size_t n = 0; n < input[0].size(); ++n) {
        input[1][n] += 0.3f * clipped[1][n];
    }
    std::vector<std::uint32_t> randomPlan;
    dsp::Pcg32 rng(99, 1);
    for (int i = 0; i < 512; ++i) {
        randomPlan.push_back(rng.next() % 701);
    }
    const std::uint32_t whole[] = {4096};
    const std::uint32_t single[] = {1};
    const std::uint32_t ragged[] = {7, 0, 64, 1, 333};
    const std::uint32_t grid[] = {32};
    const std::uint32_t offGrid[] = {31, 33};
    const std::uint32_t sparse[] = {0, 5};
    const std::uint32_t large[] = {1000};
    const std::uint32_t mixed[] = {127, 2, 0, 900};
    const std::array<std::span<const std::uint32_t>, 8> plans{single, ragged, grid,  offGrid,
                                                              sparse, large,  mixed, randomPlan};
    std::size_t identical = 0;
    std::size_t expected = 0;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        Limiter limiter;
        KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(kRate, 2, 0.004, detection)));
        limiter.setSettings(initial);
        limiter.reset();
        const Signal reference = render(limiter, input, whole, changes);
        KEEL_CHECK(reference != input);
        for (const std::span<const std::uint32_t> plan : plans) {
            limiter.setSettings(initial);
            limiter.reset();
            identical += render(limiter, input, plan, changes) == reference ? 1u : 0u;
        }
        for (const Aliasing aliasing : {Aliasing::InPlace, Aliasing::Crossed}) {
            limiter.setSettings(initial);
            limiter.reset();
            identical += render(limiter, input, ragged, changes, aliasing) == reference ? 1u : 0u;
        }
        expected += plans.size() + 2;
    }
    KEEL_CHECK_EQ(identical, expected);
}

KEEL_TEST(dsp_lookahead_limiter_reset_restores_the_output_of_a_fresh_instance) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        const Config config = limiterConfig(96000.0, 2, 0.002, detection);
        Settings settings;
        settings.ceilingDb = -2.0f;
        Settings other;
        other.ceilingDb = -12.0f;
        other.releaseSeconds = 1.0f;
        other.link = Link::Off;
        const Signal input = family(Family::Steps, 96000.0, 48000, 81);
        const std::uint32_t plan[] = {300};
        Limiter fresh;
        KEEL_REQUIRE(fresh.prepare(nrt, config));
        fresh.setSettings(settings);
        fresh.reset();
        const Signal reference = render(fresh, input, plan);
        Limiter used;
        KEEL_REQUIRE(used.prepare(nrt, config));
        used.setSettings(other);
        used.reset();
        const std::array<Change, 1> midway{{{20000, settings}}};
        static_cast<void>(render(used, family(Family::Impulses, 96000.0, 40000, 82), plan, midway));
        used.setSettings(settings);
        used.reset();
        KEEL_CHECK_EQ(used.position(), std::uint64_t{0});
        KEEL_CHECK_EQ(used.reduction().currentDb, 0.0f);
        KEEL_CHECK(render(used, input, plan) == reference);
    }
}

KEEL_TEST(dsp_lookahead_limiter_prepare_validates_and_a_failure_keeps_the_state) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    std::vector<Config> invalid(9, limiterConfig(48000.0, 2, 0.005, Detection::TruePeak));
    invalid[0].sampleRate = 7999.0;
    invalid[1].sampleRate = nan;
    invalid[2].sampleRate = 768001.0;
    invalid[3].channels = 0;
    invalid[4].channels = 65;
    invalid[5].lookaheadSeconds = 0.0009;
    invalid[6].lookaheadSeconds = 0.1001;
    invalid[7].lookaheadSeconds = nan;
    invalid[8].detection = static_cast<Detection>(2);
    Limiter limiter;
    for (const Config& config : invalid) {
        KEEL_CHECK(!limiter.prepare(nrt, config));
    }
    KEEL_CHECK(!limiter.prepared());

    Settings settings;
    settings.ceilingDb = -4.0f;
    const Signal first = family(Family::Bursts, 48000.0, 15000, 91);
    const Signal second = family(Family::ClippedNoise, 48000.0, 15000, 92);
    const std::uint32_t plan[] = {480};
    Limiter twin;
    for (Limiter* unit : {&limiter, &twin}) {
        KEEL_REQUIRE(unit->prepare(nrt, limiterConfig(48000.0, 2, 0.005, Detection::TruePeak)));
        unit->setSettings(settings);
        unit->reset();
        static_cast<void>(render(*unit, first, plan));
    }
    for (const Config& config : invalid) {
        KEEL_CHECK(!limiter.prepare(nrt, config));
    }
    KEEL_CHECK_EQ(limiter.latency(), 264u);
    KEEL_CHECK(render(limiter, second, plan) == render(twin, second, plan));

    // A new preparation keeps the settings and changes the latency.
    KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(192000.0, 1, 0.001, Detection::TruePeak)));
    KEEL_CHECK_EQ(limiter.settings().ceilingDb, -4.0f);
    KEEL_CHECK_EQ(limiter.latency(), 192u);
    KEEL_CHECK_EQ(limiter.position(), std::uint64_t{0});
}

KEEL_TEST(dsp_lookahead_limiter_settings_clamp_and_the_ceiling_converts_exactly) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Limiter limiter;
    KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(48000.0, 1, 0.001, Detection::SamplePeak)));
    Settings wild;
    wild.ceilingDb = std::numeric_limits<float>::quiet_NaN();
    wild.releaseSeconds = std::numeric_limits<float>::quiet_NaN();
    wild.link = static_cast<Link>(7);
    limiter.setSettings(wild);
    KEEL_CHECK_EQ(limiter.settings().ceilingDb, Limiter::kMinCeilingDb);
    KEEL_CHECK_EQ(limiter.settings().releaseSeconds, 0.0f);
    KEEL_CHECK(limiter.settings().link == Link::Max);
    wild.ceilingDb = 99.0f;
    wild.releaseSeconds = 99.0f;
    wild.link = Link::Mean;
    limiter.setSettings(wild);
    KEEL_CHECK_EQ(limiter.settings().ceilingDb, Limiter::kMaxCeilingDb);
    KEEL_CHECK_EQ(limiter.settings().releaseSeconds, Limiter::kMaxReleaseSeconds);
    KEEL_CHECK(limiter.settings().link == Link::Max);

    double worst = 0.0;
    for (int tenth = -600; tenth <= 120; ++tenth) {
        Settings settings;
        settings.ceilingDb = 0.1f * static_cast<float>(tenth);
        limiter.setSettings(settings);
        limiter.reset();
        const double exact = std::pow(10.0, static_cast<double>(settings.ceilingDb) / 20.0);
        worst = std::max(worst, std::fabs(limiter.ceilingGain() - exact) / exact);
    }
    std::printf("ceiling conversion: worst relative error %.3e against pow(10, dB / 20)\n", worst);
    KEEL_CHECK(worst <= 1.0e-14);
}

KEEL_TEST(dsp_lookahead_limiter_non_finite_samples_count_as_silence) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        Signal input = family(Family::Bursts, 48000.0, 24000, 101);
        Signal zeroed = input;
        const float nan = std::numeric_limits<float>::quiet_NaN();
        for (std::size_t n = 500; n < 24000; n += 997) {
            input[n % 2][n] = (n & 4) != 0 ? nan : -std::numeric_limits<float>::infinity();
            zeroed[n % 2][n] = 0.0f;
        }
        const std::uint32_t plan[] = {256};
        Limiter poisoned;
        Limiter clean;
        for (Limiter* unit : {&poisoned, &clean}) {
            KEEL_REQUIRE(unit->prepare(nrt, limiterConfig(48000.0, 2, 0.002, detection)));
        }
        const Signal fromPoison = render(poisoned, input, plan);
        KEEL_CHECK(fromPoison == render(clean, zeroed, plan));
        KEEL_CHECK(std::all_of(fromPoison[0].begin(), fromPoison[0].end(),
                               [](float x) { return std::isfinite(x); }));

        // Finite but enormous input stays finite and under the ceiling.
        Limiter loud;
        KEEL_REQUIRE(loud.prepare(nrt, limiterConfig(48000.0, 1, 0.001, detection)));
        const Signal huge(1, std::vector<float>(4800, -3.0e38f));
        const Signal output = render(loud, huge);
        KEEL_CHECK(measureExcess(output, loud.ceilingGain()).violations == 0);
        KEEL_CHECK(std::all_of(output[0].begin(), output[0].end(), [](float x) { return std::isfinite(x); }));
    }
}

KEEL_TEST(dsp_lookahead_limiter_link_max_gives_every_channel_the_smallest_gain_and_off_keeps_them_apart) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        Limiter limiter;
        KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(48000.0, 2, 0.002, detection)));
        const Signal program = family(Family::Bursts, 48000.0, 24000, 111);
        Signal unbalanced = silence(2, 24000);
        for (std::size_t n = 0; n < unbalanced[0].size(); ++n) {
            unbalanced[0][n] = 2.0f;  // +6 dB
            unbalanced[1][n] = 0.25f; // -12 dB
        }
        for (const Link link : {Link::Off, Link::Max}) {
            Settings settings;
            settings.ceilingDb = 0.0f;
            settings.link = link;
            limiter.setSettings(settings);
            limiter.reset();
            const Signal same = render(limiter, Signal{program[0], program[0]});
            KEEL_CHECK(same[0] == same[1]);

            limiter.reset();
            const Signal output = render(limiter, unbalanced);
            const float left = output[0].back() / 2.0f;
            const float right = output[1].back() / 0.25f;
            std::printf("%s link %s: gains left %.7f right %.7f\n",
                        detection == Detection::SamplePeak ? "sample-peak" : "true-peak",
                        link == Link::Off ? "off" : "max", static_cast<double>(left),
                        static_cast<double>(right));
            KEEL_CHECK(std::fabs(left - 0.5f) <= 1.0e-6f);
            if (link == Link::Off) {
                KEEL_CHECK(std::equal(output[1].begin() + limiter.latency(), output[1].end(),
                                      unbalanced[1].begin()));
            } else {
                KEEL_CHECK_EQ(left, right);
            }
        }
    }
}

namespace {

// A click is a discontinuity: an outlier in the first or second difference relative to that difference's
// own RMS over the surrounding 20 ms at 48 kHz, the five samples around it left out (as in
// linked_compressor_test.cpp). Differences below 1e-6 are ignored.
constexpr double kClickThreshold = 8.0;
constexpr std::size_t kClickRadius = 480;

struct ClickReport {
    std::size_t clicks = 0;
    double worst = 0.0;
};

ClickReport findClicks(const std::vector<float>& y, std::size_t from) {
    ClickReport report;
    for (int order = 1; order <= 2; ++order) {
        std::vector<double> difference(y.size(), 0.0);
        for (std::size_t i = 2; i < y.size(); ++i) {
            const double first = static_cast<double>(y[i]) - static_cast<double>(y[i - 1]);
            const double previous = static_cast<double>(y[i - 1]) - static_cast<double>(y[i - 2]);
            difference[i] = order == 1 ? first : first - previous;
        }
        std::vector<double> energy(y.size() + 1, 0.0);
        for (std::size_t i = 0; i < y.size(); ++i) {
            energy[i + 1] = energy[i] + difference[i] * difference[i];
        }
        for (std::size_t i = std::max<std::size_t>(from, 2); i < y.size(); ++i) {
            const double magnitude = std::fabs(difference[i]);
            if (magnitude <= 1.0e-6) {
                continue;
            }
            const std::size_t lo = i > kClickRadius ? i - kClickRadius : 0;
            const std::size_t hi = std::min(y.size(), i + kClickRadius + 1);
            const std::size_t skipLo = std::max(lo, i - 2);
            const std::size_t skipHi = std::min(hi, i + 3);
            const double sum = (energy[hi] - energy[lo]) - (energy[skipHi] - energy[skipLo]);
            const double reference =
                std::sqrt(std::max(sum, 0.0) / static_cast<double>((hi - lo) - (skipHi - skipLo)));
            report.worst = std::max(report.worst, magnitude / reference);
            report.clicks += magnitude > kClickThreshold * reference ? 1 : 0;
        }
    }
    return report;
}

} // namespace

KEEL_TEST(dsp_lookahead_limiter_automation_is_click_free_and_obeys_the_ceiling_each_sample_was_read_with) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 48000.0;
    constexpr std::size_t kStep = 7200;
    Settings base;
    base.ceilingDb = -1.0f;
    base.releaseSeconds = 0.05f;
    std::vector<Settings> sequence;
    const auto add = [&](auto edit) {
        Settings next = sequence.empty() ? base : sequence.back();
        edit(next);
        sequence.push_back(next);
    };
    add([](Settings& s) { s.ceilingDb = -12.0f; });
    add([](Settings& s) { s.ceilingDb = 0.0f; });
    add([](Settings& s) { s.link = Link::Off; });
    add([](Settings& s) {
        s.releaseSeconds = 0.005f;
        s.ceilingDb = -6.0f;
    });
    add([](Settings& s) {
        s.link = Link::Max;
        s.releaseSeconds = 0.5f;
    });
    add([](Settings& s) {
        s.ceilingDb = -3.0f;
        s.releaseSeconds = 0.05f;
    });
    std::vector<Change> changes;
    for (std::size_t i = 0; i < sequence.size(); ++i) {
        changes.push_back({(i + 1) * kStep + 11 * i, sequence[i]});
    }
    const std::size_t frames = (sequence.size() + 2) * kStep;
    Signal input = silence(2, frames);
    for (std::size_t n = 0; n < frames; ++n) {
        const double t = static_cast<double>(n) / kRate;
        input[0][n] = 2.0f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 110.0 * t));
        input[1][n] = 0.7f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 165.0 * t + 1.0));
    }
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        Limiter limiter;
        KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(kRate, 2, 0.005, detection)));
        const std::uint32_t plan[] = {256};
        limiter.setSettings(base);
        limiter.reset();
        const Signal steady = render(limiter, input, plan);

        // One frame per call, so the ceiling each input frame entered with can be read after it.
        limiter.setSettings(base);
        limiter.reset();
        Signal automated = silence(2, frames);
        std::vector<double> entryCeiling(frames);
        std::size_t change = 0;
        for (std::size_t n = 0; n < frames; ++n) {
            while (change < changes.size() && changes[change].frame <= n) {
                limiter.setSettings(changes[change++].settings);
            }
            const std::array<const float*, 2> in{input[0].data() + n, input[1].data() + n};
            const std::array<float*, 2> out{automated[0].data() + n, automated[1].data() + n};
            limiter.process(in.data(), out.data(), 1);
            entryCeiling[n] = limiter.ceilingGain();
        }
        // A sample's requirement uses the ceiling of the frame its peak is read in: the frame it entered in
        // SamplePeak mode, detectorLatency() frames later in TruePeak mode.
        std::size_t over = 0;
        for (std::size_t c = 0; c < 2; ++c) {
            for (std::size_t n = limiter.latency(); n < frames; ++n) {
                const double ceiling = entryCeiling[n - limiter.lookaheadFrames()];
                over += std::fabs(static_cast<double>(automated[c][n])) > ceiling ? 1u : 0u;
            }
        }
        std::size_t clicks = 0;
        for (std::size_t c = 0; c < 2; ++c) {
            const ClickReport still = findClicks(steady[c], kStep);
            const ClickReport moved = findClicks(automated[c], kStep);
            std::printf("%s automation channel %zu: steady worst %.2f (%zu clicks), automated worst %.2f "
                        "(%zu clicks); "
                        "samples over the ceiling they were read with %zu\n",
                        detection == Detection::SamplePeak ? "sample-peak" : "true-peak", c, still.worst,
                        still.clicks, moved.worst, moved.clicks, over);
            clicks += still.clicks + moved.clicks;
        }
        KEEL_CHECK_EQ(clicks, std::size_t{0});
        KEEL_CHECK_EQ(over, std::size_t{0});
    }
}

KEEL_TEST(dsp_lookahead_limiter_readings_report_the_current_and_block_maximum_reduction) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Limiter limiter;
    KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(48000.0, 2, 0.001, Detection::SamplePeak)));
    Settings settings;
    settings.ceilingDb = 0.0f;
    settings.releaseSeconds = 0.01f;
    settings.link = Link::Off;
    limiter.setSettings(settings);
    limiter.reset();
    Signal loud = silence(2, 4800);
    std::fill(loud[0].begin(), loud[0].end(), 4.0f); // +12.04 dB on the left only
    static_cast<void>(render(limiter, loud));
    const double expected = 20.0 * std::log10(4.0);
    KEEL_CHECK(std::fabs(static_cast<double>(limiter.reduction(0).currentDb) - expected) <= 1.0e-4);
    KEEL_CHECK(std::fabs(static_cast<double>(limiter.reduction().blockMaxDb) - expected) <= 1.0e-4);
    KEEL_CHECK_EQ(limiter.reduction(1).blockMaxDb, 0.0f);
    KEEL_CHECK_EQ(limiter.reduction(2).currentDb, 0.0f);

    const std::uint32_t plan[] = {512};
    static_cast<void>(render(limiter, silence(2, 512), plan));
    const dsp::GainReductionReading after = limiter.reduction();
    KEEL_CHECK(after.currentDb < after.blockMaxDb);
    KEEL_CHECK(std::fabs(static_cast<double>(after.blockMaxDb) - expected) <= 1.0e-4);
    const float* in = loud[0].data();
    float* out = loud[0].data();
    const std::array<const float*, 2> inputs{in, in};
    const std::array<float*, 2> outputs{out, out};
    limiter.process(inputs.data(), outputs.data(), 0);
    KEEL_CHECK_EQ(limiter.reduction().blockMaxDb, after.blockMaxDb);
    // 12 dB released with a 10 ms time constant reaches the 5.7e-6 dB snap after about 146 ms.
    static_cast<void>(render(limiter, silence(2, 9600)));
    KEEL_CHECK_EQ(limiter.reduction().currentDb, 0.0f);
}

namespace {

// Realtime-annotated callers: Clang's effect analysis checks the unit's entry points through them.
void realtimeBlock(Limiter& limiter, const Settings& settings, const float* const* inputs,
                   float* const* outputs, std::uint32_t frames) noexcept KEEL_RT {
    limiter.setSettings(settings);
    limiter.process(inputs, outputs, frames);
    static_cast<void>(limiter.reduction());
    static_cast<void>(limiter.reduction(1));
    static_cast<void>(limiter.latency());
}

void realtimeReset(Limiter& limiter) noexcept KEEL_RT {
    limiter.reset();
}

} // namespace

KEEL_TEST(dsp_lookahead_limiter_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    const base::NonRealtime nrt;
    const Signal input = family(Family::ClippedNoise, 48000.0, 512, 121);
    Signal output = silence(2, 512);
    const std::array<const float*, 2> in{input[0].data(), input[1].data()};
    const std::array<float*, 2> out{output[0].data(), output[1].data()};
    Settings a;
    a.ceilingDb = -6.0f;
    Settings b = a;
    b.link = Link::Off;
    b.releaseSeconds = 0.0f;
    b.ceilingDb = -0.3f;
    for (const Detection detection : {Detection::SamplePeak, Detection::TruePeak}) {
        Limiter limiter;
        KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(48000.0, 2, 0.005, detection)));
        KEEL_CHECK_REALTIME_SAFE("LookaheadLimiter reset, settings, process and readings", [&]() noexcept {
            realtimeReset(limiter);
            for (int block = 0; block < 64; ++block) {
                realtimeBlock(limiter, (block & 1) != 0 ? b : a, in.data(), out.data(), 512);
            }
        });
        KEEL_CHECK(std::isfinite(output[0][511]) && std::isfinite(output[1][511]));
    }
}

KEEL_TEST(dsp_lookahead_limiter_glides_take_the_same_seconds_at_every_rate) {
    // The cross-rate rule of docs/TESTING.md (the DSP library's OR-009 and OR-010, 2026-10-06), for the two
    // glides the limiter configures from its rate; the lookahead, the detector's latency and the release are
    // held at several rates by their own tests. Each glide is two cascaded smoothers of kSmoothingSeconds, 99 %
    // there in about 1.44 times that: the ceiling read from ceilingGain() as it moves from -1 to -12 dBFS, and the
    // link read from the quiet channel's reduction as Off becomes Max beside a channel held 6 dB under a full-scale
    // constant. The same seconds at every rate to within two control intervals of 44.1 kHz, and within 10 % of
    // 1.44 x kSmoothingSeconds.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    const double nominal = 1.44 * static_cast<double>(Limiter::kSmoothingSeconds);
    const double coarseTick = Limiter::kControlInterval / 44100.0;
    std::uint32_t failures = 0;
    double ceilingAt48 = 0.0;
    double linkAt48 = 0.0;
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        constexpr std::uint32_t kChange = 6400; // on the control grid
        // The ceiling.
        Limiter one;
        KEEL_REQUIRE(one.prepare(nrt, limiterConfig(rate, 1, 0.005, Detection::SamplePeak)));
        Settings settings;
        settings.ceilingDb = -1.0f;
        one.setSettings(settings);
        one.reset();
        const float zero = 0.0f;
        float sink = 0.0f;
        const float* in = &zero;
        float* out = &sink;
        for (std::uint32_t n = 0; n < kChange; ++n) {
            one.process(&in, &out, 1);
        }
        settings.ceilingDb = -12.0f;
        one.setSettings(settings);
        std::uint32_t frames = 0;
        while (std::fabs(20.0 * std::log10(one.ceilingGain()) + 12.0) > 0.11 && frames < static_cast<std::uint32_t>(rate)) {
            one.process(&in, &out, 1);
            ++frames;
        }
        const double ceiling = static_cast<double>(frames) / rate;

        // The link.
        Limiter two;
        KEEL_REQUIRE(two.prepare(nrt, limiterConfig(rate, 2, 0.005, Detection::SamplePeak)));
        Settings linked;
        linked.ceilingDb = -6.0f;
        linked.link = Link::Off;
        two.setSettings(linked);
        two.reset();
        const float loud = 1.0f;
        const float quiet = 0.1f;
        const float* inputs[] = {&loud, &quiet};
        float outs[2] = {};
        float* outputs[] = {&outs[0], &outs[1]};
        for (std::uint32_t n = 0; n < kChange; ++n) {
            two.process(inputs, outputs, 1);
        }
        const float before = two.reduction(1).currentDb;
        linked.link = Link::Max;
        two.setSettings(linked);
        const float full = two.reduction(0).currentDb; // the loud channel's, which the quiet one comes to share
        frames = 0;
        while (two.reduction(1).currentDb < 0.99f * full && frames < static_cast<std::uint32_t>(rate)) {
            two.process(inputs, outputs, 1);
            ++frames;
        }
        const double link = static_cast<double>(frames) / rate;
        if (rate == 48000.0) {
            ceilingAt48 = ceiling;
            linkAt48 = link;
        }
        const bool ok = std::fabs(ceiling - ceilingAt48) <= 2.0 * coarseTick && std::fabs(link - linkAt48) <= 2.0 * coarseTick &&
                        std::fabs(ceiling - nominal) <= 0.1 * nominal && std::fabs(link - nominal) <= 0.1 * nominal &&
                        before < 0.01f && full > 5.9f;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: ceiling glide 99 %% in %.2f ms; link Off -> Max: the quiet channel's reduction from %.3f to "
                    "99 %% of %.2f dB in %.2f ms (nominal %.1f ms)%s\n",
                    rate, 1e3 * ceiling, static_cast<double>(before), static_cast<double>(full), 1e3 * link, 1e3 * nominal,
                    ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_lookahead_limiter_ceiling_glides_per_sample_without_a_staircase) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P4): the ceiling glides through two
    // cascaded smoothers at the ticks and ramps per sample in between. A ceiling held for 31 frames and
    // caught up on the 32nd passed every suite: the check that no output exceeds the ceiling it was read
    // with reads that ceiling itself, so a held one cannot fail it, and the click detector sat far under its
    // threshold. Read frame by frame while the ceiling glides from -1 to -12 dBFS, each control interval's
    // 32 steps of ceilingGain() must be equal to within a factor of 2; a staircase puts an interval's whole
    // movement into one step, a factor of 32.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        Limiter limiter;
        KEEL_REQUIRE(limiter.prepare(nrt, limiterConfig(rate, 1, 0.005, Detection::SamplePeak)));
        Settings settings;
        settings.ceilingDb = -1.0f;
        limiter.setSettings(settings);
        limiter.reset();
        constexpr std::uint32_t kChange = 960; // on the control grid
        const auto total = kChange + static_cast<std::uint32_t>(0.2 * rate);
        std::vector<double> reading(total, 0.0);
        const float x = 0.0f;
        float y = 0.0f;
        const float* in = &x;
        float* out = &y;
        for (std::uint32_t n = 0; n < total; ++n) {
            if (n == kChange) {
                settings.ceilingDb = -12.0f;
                limiter.setSettings(settings);
            }
            limiter.process(&in, &out, 1);
            reading[n] = limiter.ceilingGain();
        }
        double worstRatio = 0.0;
        std::uint32_t still = 0;
        const std::uint32_t interval = Limiter::kControlInterval;
        for (std::uint32_t start = kChange + 10 * interval; start < kChange + 60 * interval; start += interval) {
            double largest = 0.0;
            double sum = 0.0;
            for (std::uint32_t n = start; n < start + interval; ++n) {
                const double move = std::fabs(reading[n] - reading[n - 1]);
                largest = std::max(largest, move);
                sum += move;
            }
            still += sum > 0.0 ? 0u : 1u;
            worstRatio = std::max(worstRatio, sum > 0.0 ? largest / (sum / interval) : 0.0);
        }
        const double from = std::pow(10.0, -1.0 / 20.0);
        const double to = std::pow(10.0, -12.0 / 20.0);
        const bool ok = still == 0 && worstRatio <= 2.0 && std::fabs(reading[kChange - 1] - from) <= 1e-9 * from &&
                        std::fabs(reading[total - 1] - to) <= 1e-6 * to;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: ceiling %.6f before, %.6f 200 ms after; in the glide the largest step of an interval is "
                    "at most %.3f x its mean, %u intervals still%s\n",
                    rate, reading[kChange - 1], reading[total - 1], worstRatio, still, ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}
