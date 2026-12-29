#include <keel/dsp/conversions.hpp>
#include <keel/dsp/gain_reduction_curve.hpp>
#include <keel/dsp/linked_compressor.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/dsp/rng.hpp>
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
#include <vector>

using namespace keel;

namespace {

using Compressor = dsp::LinkedCompressor;
using Settings = dsp::LinkedCompressorSettings;
using Config = dsp::LinkedCompressorConfig;
using Link = dsp::ChannelLink;
using Detection = dsp::LevelDetection;
using Signal = std::vector<std::vector<float>>; // [channel][frame]

constexpr double kOneMinusInverseE = 1.0 - 1.0 / std::numbers::e;

Config configFor(double rate, std::uint32_t channels, std::uint32_t keys = 0, double maxLookahead = 0.0) {
    Config config;
    config.sampleRate = rate;
    config.channels = channels;
    config.sidechainChannels = keys;
    config.maxLookaheadSeconds = maxLookahead;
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
// every change so each setSettings() lands on the same absolute frame whatever the plan. InPlace
// writes each output over its own input; Crossed writes output c over input channels - 1 - c.
Signal render(Compressor& compressor, const Signal& input, std::span<const std::uint32_t> plan,
              std::span<const Change> changes = {}, const Signal* key = nullptr,
              Aliasing aliasing = Aliasing::None) {
    const std::size_t channels = input.size();
    const std::size_t total = input[0].size();
    Signal buffers = aliasing == Aliasing::None ? silence(channels, total) : input;
    std::array<const float*, Compressor::kMaxChannels> in{};
    std::array<float*, Compressor::kMaxChannels> out{};
    std::array<const float*, Compressor::kMaxChannels> keys{};
    std::size_t frame = 0;
    std::size_t block = 0;
    std::size_t change = 0;
    while (frame < total) {
        while (change < changes.size() && changes[change].frame <= frame) {
            compressor.setSettings(changes[change].settings);
            ++change;
        }
        const std::size_t limit = change < changes.size() ? std::min<std::size_t>(total, changes[change].frame) : total;
        const auto frames = static_cast<std::uint32_t>(std::min<std::size_t>(plan[block++ % plan.size()], limit - frame));
        for (std::size_t c = 0; c < channels; ++c) {
            const std::size_t target = aliasing == Aliasing::Crossed ? channels - 1 - c : c;
            in[c] = aliasing == Aliasing::None ? input[c].data() + frame : buffers[c].data() + frame;
            out[c] = buffers[target].data() + frame;
        }
        for (std::size_t k = 0; key != nullptr && k < key->size(); ++k) {
            keys[k] = (*key)[k].data() + frame;
        }
        compressor.process(in.data(), out.data(), frames, key != nullptr ? keys.data() : nullptr);
        frame += frames;
    }
    if (aliasing == Aliasing::Crossed) {
        std::reverse(buffers.begin(), buffers.end());
    }
    return buffers;
}

Signal render(Compressor& compressor, const Signal& input, std::uint32_t block = 512) {
    const std::uint32_t plan[] = {block};
    return render(compressor, input, plan);
}

Signal constant(std::size_t channels, std::size_t frames, float value) {
    return Signal(channels, std::vector<float>(frames, value));
}

Signal sine(std::size_t channels, std::size_t frames, double rate, double hz, float amplitude) {
    Signal signal = silence(channels, frames);
    for (std::size_t c = 0; c < channels; ++c) {
        for (std::size_t n = 0; n < frames; ++n) {
            signal[c][n] =
                amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * hz * static_cast<double>(n) / rate +
                                                        0.7 * static_cast<double>(c)));
        }
    }
    return signal;
}

// White noise under a slow envelope with loud bursts, a different stream per channel.
Signal programme(std::size_t channels, std::size_t frames, double rate, std::uint64_t seed) {
    Signal signal = silence(channels, frames);
    for (std::size_t c = 0; c < channels; ++c) {
        const dsp::WhiteNoise noise(seed, static_cast<std::uint32_t>(c));
        for (std::size_t n = 0; n < frames; ++n) {
            const double t = static_cast<double>(n) / rate;
            const double envelope = 0.02 + 0.5 *
                                               (0.5 + 0.5 * std::sin(2.0 * std::numbers::pi * 1.3 * t +
                                                                     static_cast<double>(c))) *
                                               (std::fmod(t, 0.37) < 0.05 ? 1.5 : 0.3);
            signal[c][n] = static_cast<float>(envelope) * noise.at(static_cast<std::int64_t>(n));
        }
    }
    return signal;
}

// Frames from the start of a step until `fraction(frame)` first reaches 1 - 1/e, interpolated between
// the two frames around it; frame k's update completes at time k + 1.
template <class Fraction>
double crossingFrames(Fraction fraction, std::uint32_t limit) {
    double previous = 0.0;
    for (std::uint32_t frame = 0; frame < limit; ++frame) {
        const double now = fraction(frame);
        if (now >= kOneMinusInverseE) {
            return static_cast<double>(frame) + (kOneMinusInverseE - previous) / (now - previous);
        }
        previous = now;
    }
    return -1.0;
}

// Processes one frame of a mono compressor and returns its output.
float step(Compressor& compressor, float x) {
    const float* in = &x;
    float y = 0.0f;
    float* out = &y;
    compressor.process(&in, &out, 1);
    return y;
}

} // namespace

KEEL_TEST(dsp_linked_compressor_static_curve_matches_the_formula_once_settled) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(48000.0, 1)));
    double worst = 0.0;
    std::size_t points = 0;
    for (const Detection detection : {Detection::Peak, Detection::Rms}) {
        for (const float makeup : {0.0f, 6.0f}) {
            for (const float knee : {0.0f, 10.0f}) {
                Settings settings;
                settings.thresholdDb = -20.0f;
                settings.ratio = 4.0f;
                settings.kneeDb = knee;
                settings.attackSeconds = 0.001f;
                settings.releaseSeconds = 0.01f;
                settings.detection = detection;
                settings.rmsSeconds = 0.01f;
                settings.makeupDb = makeup;
                for (int level = -60; level <= 12; ++level) {
                    compressor.setSettings(settings);
                    compressor.reset();
                    const auto amplitude = static_cast<float>(dsp::exactDbToGain(static_cast<double>(level)));
                    const Signal output = render(compressor, constant(1, 24000, amplitude));
                    const double exactLevel = 20.0 * std::log10(static_cast<double>(amplitude));
                    const double expected =
                        static_cast<double>(makeup) -
                        dsp::GainReductionCurve::reduction(exactLevel + 20.0, 0.5 * static_cast<double>(knee), 0.75);
                    const double measured =
                        20.0 * std::log10(static_cast<double>(output[0].back()) / static_cast<double>(amplitude));
                    worst = std::max(worst, std::fabs(measured - expected));
                    ++points;
                }
            }
        }
    }
    std::printf("compressor static curve: %zu levels, worst |measured gain - formula| %.3e dB\n", points, worst);
    // fastLog2 and fastPow2 contribute up to 2e-5 dB; the settled followers nothing measurable.
    KEEL_CHECK(worst <= 1.0e-4);
}

KEEL_TEST(dsp_linked_compressor_gain_reduction_reaches_63_percent_at_the_attack_and_release_times) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    const auto quiet = static_cast<float>(dsp::exactDbToGain(-40.0));
    const auto loud = static_cast<float>(dsp::exactDbToGain(-10.0));
    double worst = 0.0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const auto& [attack, release] : {std::pair{0.001f, 0.05f}, std::pair{0.01f, 0.5f}}) {
            Compressor compressor;
            KEEL_REQUIRE(compressor.prepare(nrt, configFor(rate, 1)));
            Settings settings;
            settings.thresholdDb = -30.0f;
            settings.ratio = 4.0f;
            settings.kneeDb = 0.0f;
            settings.attackSeconds = attack;
            settings.releaseSeconds = release;
            compressor.setSettings(settings);
            compressor.reset();
            for (int n = 0; n < 100; ++n) {
                static_cast<void>(step(compressor, quiet));
            }
            const double full = static_cast<double>(dsp::GainReductionCurve(-30.0f, 4.0f, 0.0f).reductionDb(
                static_cast<float>(20.0 * std::log10(static_cast<double>(loud)))));
            const double rise = crossingFrames(
                [&](std::uint32_t) {
                    static_cast<void>(step(compressor, loud));
                    return static_cast<double>(compressor.reduction().currentDb) / full;
                },
                static_cast<std::uint32_t>(rate));
            for (auto n = static_cast<std::uint32_t>(25.0 * static_cast<double>(attack) * static_cast<double>(rate)); n > 0; --n) {
                static_cast<void>(step(compressor, loud));
            }
            const double fall = crossingFrames(
                [&](std::uint32_t) {
                    static_cast<void>(step(compressor, quiet));
                    return 1.0 - static_cast<double>(compressor.reduction().currentDb) / full;
                },
                static_cast<std::uint32_t>(10.0 * rate));
            const double riseError = rise - static_cast<double>(attack) * rate;
            const double fallError = fall - static_cast<double>(release) * rate;
            std::printf("compressor %6.0f Hz: %.1f dB of reduction, attack %.3f s measured %8.4f ms (%+.4f samples), "
                        "release %.2f s measured %9.4f ms (%+.4f samples)\n",
                        rate, full, static_cast<double>(attack), 1000.0 * rise / rate, riseError,
                        static_cast<double>(release), 1000.0 * fall / rate, fallError);
            worst = std::max({worst, std::fabs(riseError), std::fabs(fallError)});
        }
    }
    KEEL_CHECK(worst <= 0.02);
}

KEEL_TEST(dsp_linked_compressor_output_is_bit_identical_for_every_block_partition) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 44100.0;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(kRate, 3, 2, 0.02)));
    Settings initial;
    initial.thresholdDb = -24.0f;
    initial.ratio = 3.0f;
    initial.attackSeconds = 0.002f;
    initial.releaseSeconds = 0.08f;
    initial.lookaheadSeconds = 0.005f;
    Settings a = initial;
    a.link = Link::Off;
    a.detection = Detection::Rms;
    a.kneeDb = 12.0f;
    a.makeupDb = 4.0f;
    a.sidechainHighPassHz = 150.0f;
    Settings b = a;
    b.link = Link::Mean;
    b.lookaheadSeconds = 0.012f;
    b.ratio = std::numeric_limits<float>::infinity();
    b.thresholdDb = -30.0f;
    Settings c = b; // arrives during b's lookahead fade, so its lookahead waits for the fade to end
    c.link = Link::Max;
    c.sidechainHighPassHz = 0.0f;
    c.detection = Detection::Peak;
    c.attackSeconds = 0.0f;
    c.releaseSeconds = 0.3f;
    c.lookaheadSeconds = 0.0f;
    const std::array<Change, 4> changes{{{9001, a}, {40000, b}, {40100, c}, {70001, initial}}};
    const Signal input = programme(3, 2 * 44100, kRate, 7);
    const Signal key = programme(2, 2 * 44100, kRate, 8);
    const std::uint32_t whole[] = {4096};
    compressor.setSettings(initial);
    compressor.reset();
    const Signal reference = render(compressor, input, whole, changes);
    compressor.setSettings(initial);
    compressor.reset();
    const Signal keyed = render(compressor, input, whole, changes, &key);
    KEEL_CHECK(reference != keyed);
    KEEL_CHECK(reference != input);

    std::vector<std::uint32_t> randomPlan;
    dsp::Pcg32 rng(99, 1);
    for (int i = 0; i < 512; ++i) {
        randomPlan.push_back(rng.next() % 701);
    }
    const std::uint32_t single[] = {1};
    const std::uint32_t ragged[] = {7, 0, 64, 1, 333};
    const std::uint32_t grid[] = {32};
    const std::uint32_t offGrid[] = {31, 33};
    const std::uint32_t sparse[] = {0, 5};
    const std::uint32_t large[] = {1000};
    const std::uint32_t mixed[] = {127, 2, 0, 900};
    const std::array<std::span<const std::uint32_t>, 8> plans{single, ragged, grid, offGrid, sparse, large, mixed,
                                                              randomPlan};
    std::size_t identical = 0;
    for (const std::span<const std::uint32_t> plan : plans) {
        compressor.setSettings(initial);
        compressor.reset();
        identical += render(compressor, input, plan, changes) == reference ? 1u : 0u;
        compressor.setSettings(initial);
        compressor.reset();
        identical += render(compressor, input, plan, changes, &key) == keyed ? 1u : 0u;
    }
    for (const Aliasing aliasing : {Aliasing::InPlace, Aliasing::Crossed}) {
        compressor.setSettings(initial);
        compressor.reset();
        identical += render(compressor, input, ragged, changes, nullptr, aliasing) == reference ? 1u : 0u;
    }
    KEEL_CHECK_EQ(identical, 2 * plans.size() + 2);
}

KEEL_TEST(dsp_linked_compressor_silence_stays_zero_and_signals_below_the_knee_pass_bit_exactly) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 48000.0;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(kRate, 2, 0, 0.01)));
    for (const Detection detection : {Detection::Peak, Detection::Rms}) {
        Settings settings;
        settings.thresholdDb = -20.0f;
        settings.kneeDb = 6.0f; // the knee starts at -23 dB
        settings.detection = detection;
        settings.lookaheadSeconds = 0.004f;
        settings.sidechainHighPassHz = 80.0f;
        compressor.setSettings(settings);
        compressor.reset();
        const std::uint32_t latency = compressor.latency();
        KEEL_CHECK_EQ(latency, 192u);
        const Signal zeros = render(compressor, silence(2, 48000));
        KEEL_CHECK(zeros == silence(2, 48000));
        KEEL_CHECK_EQ(compressor.reduction().currentDb, 0.0f);
        KEEL_CHECK_EQ(compressor.reduction().blockMaxDb, 0.0f);

        compressor.reset();
        const Signal quiet = sine(2, 48000, kRate, 997.0, static_cast<float>(dsp::exactDbToGain(-24.0)));
        const Signal output = render(compressor, quiet, 256);
        std::size_t mismatches = 0;
        for (std::size_t c = 0; c < 2; ++c) {
            for (std::size_t n = 0; n < output[c].size(); ++n) {
                const float expected = n < latency ? 0.0f : quiet[c][n - latency];
                mismatches += output[c][n] == expected ? 0u : 1u;
            }
        }
        KEEL_CHECK_EQ(mismatches, std::size_t{0});
        KEEL_CHECK_EQ(compressor.reduction().blockMaxDb, 0.0f);
    }
}

KEEL_TEST(dsp_linked_compressor_lookahead_lands_an_impulse_at_the_reported_latency) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::size_t misplaced = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        Compressor compressor;
        KEEL_REQUIRE(compressor.prepare(nrt, configFor(rate, 2, 0, 0.02)));
        for (const float lookahead : {0.0f, 0.0005f, 0.001f, 0.005f, 0.02f}) {
            Settings settings;
            settings.thresholdDb = 0.0f;
            settings.lookaheadSeconds = lookahead;
            compressor.setSettings(settings);
            compressor.reset();
            const auto expected = static_cast<std::uint32_t>(static_cast<double>(lookahead) * rate + 0.5);
            KEEL_CHECK_EQ(compressor.latency(), expected);
            Signal impulse = silence(2, 4096);
            impulse[0][100] = 0.5f;
            impulse[1][101] = -0.25f;
            const Signal output = render(compressor, impulse, 100);
            for (std::size_t n = 0; n < 4096; ++n) {
                misplaced += output[0][n] == (n == 100 + expected ? 0.5f : 0.0f) ? 0u : 1u;
                misplaced += output[1][n] == (n == 101 + expected ? -0.25f : 0.0f) ? 0u : 1u;
            }
        }
    }
    KEEL_CHECK_EQ(misplaced, std::size_t{0});

    // With 5 ms of lookahead and a 1 ms attack the reduction is 99 % complete (1 - e^-5) when a step
    // reaches the output; without lookahead its first sample passes almost untouched.
    constexpr double kRate = 48000.0;
    const Signal burst = [] {
        Signal signal = silence(1, 9600);
        std::fill(signal[0].begin() + 4800, signal[0].end(), 0.9f);
        return signal;
    }();
    const double full = static_cast<double>(dsp::GainReductionCurve(-20.0f, 10.0f, 0.0f).reductionDb(
        static_cast<float>(20.0 * std::log10(0.9))));
    for (const float lookahead : {0.0f, 0.005f}) {
        Compressor compressor;
        KEEL_REQUIRE(compressor.prepare(nrt, configFor(kRate, 1, 0, 0.005)));
        Settings settings;
        settings.thresholdDb = -20.0f;
        settings.ratio = 10.0f;
        settings.kneeDb = 0.0f;
        settings.attackSeconds = 0.001f;
        settings.lookaheadSeconds = lookahead;
        compressor.setSettings(settings);
        compressor.reset();
        const Signal output = render(compressor, burst, 64);
        const std::size_t first = 4800 + compressor.latency();
        const double reduction = -20.0 * std::log10(static_cast<double>(output[0][first]) / 0.9);
        const double predicted = full * (1.0 - std::exp(-(static_cast<double>(compressor.latency()) + 1.0) / 48.0));
        std::printf("lookahead %.3f s: first burst sample reduced %.3f dB (predicted %.3f, full %.3f)\n",
                    static_cast<double>(lookahead), reduction, predicted, full);
        KEEL_CHECK(std::fabs(reduction - predicted) <= 1.0e-3);
    }
}

namespace {

double rmsDb(const std::vector<float>& signal, std::size_t begin, std::size_t end) {
    double sum = 0.0;
    for (std::size_t n = begin; n < end; ++n) {
        sum += static_cast<double>(signal[n]) * static_cast<double>(signal[n]);
    }
    return 10.0 * std::log10(sum / static_cast<double>(end - begin));
}

// Renders in 64-frame blocks and returns the mean of channel 0's current reduction over the blocks that
// start at or after `from`.
double meanReduction(Compressor& compressor, const Signal& input, const Signal* key, std::size_t from,
                     Signal* output = nullptr) {
    const std::uint32_t plan[] = {64};
    double sum = 0.0;
    std::size_t count = 0;
    Signal rendered = silence(input.size(), 0);
    for (std::size_t start = 0; start < input[0].size(); start += 64) {
        Signal slice = silence(input.size(), 64);
        Signal keySlice = key != nullptr ? silence(key->size(), 64) : Signal{};
        for (std::size_t c = 0; c < input.size(); ++c) {
            std::copy_n(input[c].begin() + static_cast<std::ptrdiff_t>(start), 64, slice[c].begin());
        }
        for (std::size_t k = 0; key != nullptr && k < key->size(); ++k) {
            std::copy_n((*key)[k].begin() + static_cast<std::ptrdiff_t>(start), 64, keySlice[k].begin());
        }
        const Signal out = render(compressor, slice, plan, {}, key != nullptr ? &keySlice : nullptr);
        for (std::size_t c = 0; c < input.size(); ++c) {
            rendered[c].insert(rendered[c].end(), out[c].begin(), out[c].end());
        }
        if (start >= from) {
            sum += static_cast<double>(compressor.reduction(0).currentDb);
            ++count;
        }
    }
    if (output != nullptr) {
        *output = rendered;
    }
    return sum / static_cast<double>(count);
}

} // namespace

KEEL_TEST(dsp_linked_compressor_external_key_drives_the_gain_and_its_high_pass_touches_only_the_detector) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 48000.0;
    constexpr std::size_t kFrames = 48000;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(kRate, 2, 1)));
    Settings settings;
    settings.thresholdDb = -30.0f;
    settings.ratio = 4.0f;
    settings.kneeDb = 0.0f;
    settings.attackSeconds = 0.001f;
    settings.releaseSeconds = 0.05f;
    settings.detection = Detection::Rms;
    settings.rmsSeconds = 0.05f;
    compressor.setSettings(settings);

    // A silent key leaves a loud input untouched, bit for bit.
    compressor.reset();
    const Signal loud = sine(2, kFrames, kRate, 997.0, 0.5f);
    const Signal silentKey = silence(1, kFrames);
    const std::uint32_t plan[] = {512};
    KEEL_CHECK(render(compressor, loud, plan, {}, &silentKey) == loud);
    KEEL_CHECK_EQ(compressor.reduction().blockMaxDb, 0.0f);

    // A loud mono key reduces both channels of a quiet input equally, by the curve at the key's RMS.
    compressor.reset();
    const Signal quiet = sine(2, kFrames, kRate, 997.0, 0.01f);
    const Signal loudKey = sine(1, kFrames, kRate, 1000.0, 0.5f);
    Signal keyed;
    const double keyedReduction = meanReduction(compressor, quiet, &loudKey, kFrames / 2, &keyed);
    const double expected = 0.75 * (20.0 * std::log10(0.5 * std::sqrt(0.5)) + 30.0);
    KEEL_CHECK_EQ(compressor.reduction(0).currentDb, compressor.reduction(1).currentDb);
    const double applied = rmsDb(quiet[1], kFrames / 2, kFrames) - rmsDb(keyed[1], kFrames / 2, kFrames);
    std::printf("external key: mean reduction %.4f dB (expected %.4f), applied to the other channel %.4f dB\n",
                keyedReduction, expected, applied);
    KEEL_CHECK(std::fabs(keyedReduction - expected) <= 0.01);
    KEEL_CHECK(std::fabs(applied - expected) <= 0.02);

    // Internal key: a 2 kHz key high-pass hides a loud 50 Hz tone from the detector, and the tone itself
    // leaves at full level, so the filter is on the detector path only.
    for (const float highPass : {0.0f, 2000.0f}) {
        Settings filtered = settings;
        filtered.sidechainHighPassHz = highPass;
        compressor.setSettings(filtered);
        compressor.reset();
        const Signal bass = sine(2, kFrames, kRate, 50.0, 0.5f);
        Signal output;
        const double reduction = meanReduction(compressor, bass, nullptr, kFrames / 2, &output);
        const double level = rmsDb(output[0], 3 * kFrames / 4, kFrames) - rmsDb(bass[0], 3 * kFrames / 4, kFrames);
        std::printf("50 Hz tone, key high-pass %.0f Hz: mean reduction %.5f dB, output level change %+.5f dB\n",
                    static_cast<double>(highPass), reduction, level);
        if (highPass == 0.0f) {
            KEEL_CHECK(reduction > 10.0);
        } else {
            KEEL_CHECK(reduction < 1.0e-3);
            KEEL_CHECK(std::fabs(level) < 1.0e-3);
        }
    }

    // The high-pass is the RBJ Butterworth design: a key tone at the corner reads 3.0103 dB low.
    Settings corner = settings;
    corner.sidechainHighPassHz = 1000.0f;
    compressor.setSettings(corner);
    compressor.reset();
    const double atCorner = meanReduction(compressor, sine(2, kFrames, kRate, 1000.0, 0.5f), nullptr, kFrames / 2);
    compressor.setSettings(settings);
    compressor.reset();
    const auto lowered = static_cast<float>(0.5 * dsp::exactDbToGain(-10.0 * std::log10(2.0)));
    const double unfiltered = meanReduction(compressor, sine(2, kFrames, kRate, 1000.0, lowered), nullptr, kFrames / 2);
    std::printf("key high-pass at its corner: reduction %.4f dB, same key 3.0103 dB lower unfiltered %.4f dB\n",
                atCorner, unfiltered);
    KEEL_CHECK(std::fabs(atCorner - unfiltered) <= 0.01);
}

KEEL_TEST(dsp_linked_compressor_links_balance_channels_by_the_loudest_or_the_mean_key) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 48000.0;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(kRate, 2)));
    Settings settings;
    settings.thresholdDb = -30.0f;
    settings.ratio = 4.0f;
    settings.kneeDb = 0.0f;
    settings.attackSeconds = 0.001f;
    settings.releaseSeconds = 0.05f;
    const auto loud = static_cast<float>(dsp::exactDbToGain(-10.0));
    const auto soft = static_cast<float>(dsp::exactDbToGain(-40.0));
    const Signal program = programme(1, 48000, kRate, 3);
    for (const Link link : {Link::Off, Link::Max, Link::Mean}) {
        settings.link = link;
        compressor.setSettings(settings);
        // Identical channels leave identical outputs in every mode.
        compressor.reset();
        const Signal same = render(compressor, Signal{program[0], program[0]});
        KEEL_CHECK(same[0] == same[1]);

        compressor.reset();
        Signal unbalanced = constant(2, 24000, loud);
        std::fill(unbalanced[1].begin(), unbalanced[1].end(), soft);
        const Signal output = render(compressor, unbalanced);
        const double left = static_cast<double>(compressor.reduction(0).currentDb);
        const double right = static_cast<double>(compressor.reduction(1).currentDb);
        const double level = static_cast<double>(dsp::LevelDetector::powerToDb(
            link == Link::Mean ? 0.5 * (static_cast<double>(loud) * static_cast<double>(loud) + static_cast<double>(soft) * static_cast<double>(soft))
                               : static_cast<double>(loud) * static_cast<double>(loud)));
        const double expected = 0.75 * (level + 30.0);
        std::printf("link %s: reductions left %.5f dB right %.5f dB (expected %.5f)\n",
                    link == Link::Off ? "off" : (link == Link::Max ? "max" : "mean"), left, right, expected);
        KEEL_CHECK(std::fabs(left - expected) <= 1.0e-3);
        if (link == Link::Off) {
            KEEL_CHECK_EQ(right, 0.0);
            KEEL_CHECK(output[1] == unbalanced[1]);
        } else {
            KEEL_CHECK_EQ(left, right);
            KEEL_CHECK(output[1].back() < soft);
        }
    }
}

KEEL_TEST(dsp_linked_compressor_readings_report_the_current_and_block_maximum_reduction) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(48000.0, 1)));
    Settings settings;
    settings.thresholdDb = -30.0f;
    settings.ratio = 4.0f;
    settings.kneeDb = 0.0f;
    settings.attackSeconds = 0.0f;
    settings.releaseSeconds = 0.01f;
    compressor.setSettings(settings);
    compressor.reset();
    Signal block = silence(1, 512);
    std::fill(block[0].begin() + 100, block[0].begin() + 150, static_cast<float>(dsp::exactDbToGain(-10.0)));
    const std::uint32_t whole[] = {512};
    static_cast<void>(render(compressor, block, whole));
    const dsp::GainReductionReading first = compressor.reduction();
    const double full = 15.0;
    KEEL_CHECK(std::fabs(static_cast<double>(first.blockMaxDb) - full) <= 1.0e-4);
    KEEL_CHECK(std::fabs(static_cast<double>(first.currentDb) - full * std::exp(-362.0 / 480.0)) <= 1.0e-3);

    static_cast<void>(render(compressor, silence(1, 512), whole));
    const dsp::GainReductionReading second = compressor.reduction();
    KEEL_CHECK(std::fabs(static_cast<double>(second.blockMaxDb) - full * std::exp(-363.0 / 480.0)) <= 1.0e-3);
    KEEL_CHECK(second.currentDb < second.blockMaxDb);
    const std::uint32_t nothing[] = {0};
    const float* in = block[0].data();
    float* out = block[0].data();
    compressor.process(&in, &out, 0);
    KEEL_CHECK_EQ(compressor.reduction().blockMaxDb, second.blockMaxDb);
    KEEL_CHECK_EQ(compressor.reduction().currentDb, second.currentDb);
    KEEL_CHECK_EQ(compressor.reduction(1).blockMaxDb, 0.0f);
    static_cast<void>(nothing);
}

namespace {

// A click is a discontinuity: an outlier in the sample-to-sample difference or the second difference
// relative to that difference's own RMS over the surrounding 20 ms (the five samples around the one
// tested left out, so a click cannot raise its own reference). A smooth signal, including one whose
// gain moves at compressor speeds, stays within a few times that level; a step adds its full height to
// one sample of each. Differences below 1e-6 are ignored.
constexpr double kClickThreshold = 8.0;
constexpr std::size_t kClickRadius = 480;

struct ClickReport {
    std::size_t clicks = 0;
    std::size_t first = 0;
    double worst = 0.0; ///< largest difference over its local RMS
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
            const double reference = std::sqrt(std::max(sum, 0.0) / static_cast<double>((hi - lo) - (skipHi - skipLo)));
            report.worst = std::max(report.worst, magnitude / reference);
            if (magnitude > kClickThreshold * reference) {
                report.first = report.clicks == 0 ? i : report.first;
                ++report.clicks;
            }
        }
    }
    return report;
}

} // namespace

KEEL_TEST(dsp_linked_compressor_automation_of_every_setting_is_click_free) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 48000.0;
    constexpr std::size_t kStep = 4800;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(kRate, 2, 0, 0.01)));
    Settings base;
    base.thresholdDb = -30.0f;
    base.ratio = 4.0f;
    base.kneeDb = 6.0f;
    base.attackSeconds = 0.005f;
    base.releaseSeconds = 0.1f;
    std::vector<Settings> sequence;
    const auto add = [&](auto edit) {
        Settings next = sequence.empty() ? base : sequence.back();
        edit(next);
        sequence.push_back(next);
    };
    add([](Settings& s) { s.thresholdDb = 0.0f; });
    add([](Settings& s) { s.thresholdDb = -50.0f; s.ratio = std::numeric_limits<float>::infinity(); });
    add([](Settings& s) { s.kneeDb = 24.0f; s.makeupDb = 12.0f; });
    add([](Settings& s) { s.makeupDb = -24.0f; s.ratio = 1.5f; });
    add([](Settings& s) { s.detection = Detection::Rms; s.ratio = 8.0f; });
    add([](Settings& s) { s.link = Link::Off; });
    add([](Settings& s) { s.sidechainHighPassHz = 500.0f; });
    add([](Settings& s) { s.sidechainHighPassHz = 5000.0f; });
    add([](Settings& s) { s.sidechainHighPassHz = 0.0f; s.detection = Detection::Peak; });
    add([](Settings& s) { s.lookaheadSeconds = 0.003f; });
    add([](Settings& s) { s.lookaheadSeconds = 0.0f; });
    add([](Settings& s) { s.attackSeconds = 0.0005f; s.releaseSeconds = 0.02f; });
    add([](Settings& s) { s.link = Link::Mean; s.thresholdDb = -20.0f; s.makeupDb = 0.0f; });
    std::vector<Change> changes;
    for (std::size_t i = 0; i < sequence.size(); ++i) {
        changes.push_back({(i + 1) * kStep + 7 * i, sequence[i]});
    }
    const std::size_t frames = (sequence.size() + 2) * kStep;
    Signal input = silence(2, frames);
    for (std::size_t n = 0; n < frames; ++n) {
        const double t = static_cast<double>(n) / kRate;
        input[0][n] = 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 220.0 * t));
        input[1][n] = 0.25f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 330.0 * t + 1.0));
    }
    const std::uint32_t plan[] = {256};
    compressor.setSettings(base);
    compressor.reset();
    const Signal steady = render(compressor, input, plan);
    compressor.setSettings(base);
    compressor.reset();
    const Signal automated = render(compressor, input, plan, changes);
    std::size_t clicks = 0;
    for (std::size_t c = 0; c < 2; ++c) {
        // From the first change on: the tones' own onset is not automation.
        const ClickReport still = findClicks(steady[c], kStep);
        const ClickReport moved = findClicks(automated[c], kStep);
        std::printf("automation channel %zu: steady worst %.2f (%zu clicks), automated worst %.2f (%zu clicks, first "
                    "at %zu)\n",
                    c, still.worst, still.clicks, moved.worst, moved.clicks, moved.first);
        clicks += still.clicks + moved.clicks;
        KEEL_CHECK(std::all_of(automated[c].begin(), automated[c].end(), [](float x) { return std::isfinite(x); }));
    }
    KEEL_CHECK_EQ(clicks, std::size_t{0});
}

KEEL_TEST(dsp_linked_compressor_reset_restores_the_output_of_a_fresh_instance) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 96000.0;
    const Config config = configFor(kRate, 2, 2, 0.01);
    Settings settings;
    settings.detection = Detection::Rms;
    settings.sidechainHighPassHz = 100.0f;
    settings.lookaheadSeconds = 0.002f;
    settings.makeupDb = 3.0f;
    Settings other = settings;
    other.thresholdDb = -40.0f;
    other.attackSeconds = 0.02f;
    other.link = Link::Off;
    other.sidechainHighPassHz = 3000.0f;
    other.lookaheadSeconds = 0.008f;
    const Signal input = programme(2, 48000, kRate, 11);
    const Signal key = programme(2, 48000, kRate, 12);
    const std::uint32_t plan[] = {300};

    Compressor fresh;
    KEEL_REQUIRE(fresh.prepare(nrt, config));
    fresh.setSettings(settings);
    fresh.reset();
    const Signal reference = render(fresh, input, plan, {}, &key);

    Compressor used;
    KEEL_REQUIRE(used.prepare(nrt, config));
    used.setSettings(other);
    used.reset();
    const std::array<Change, 1> midway{{{20000, settings}}};
    static_cast<void>(render(used, programme(2, 40000, kRate, 13), plan, midway, nullptr));
    used.setSettings(settings);
    used.reset();
    KEEL_CHECK_EQ(used.position(), std::uint64_t{0});
    KEEL_CHECK_EQ(used.reduction().currentDb, 0.0f);
    KEEL_CHECK(render(used, input, plan, {}, &key) == reference);
}

KEEL_TEST(dsp_linked_compressor_prepare_validates_and_a_failure_keeps_the_state) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    const double nan = std::numeric_limits<double>::quiet_NaN();
    std::vector<Config> invalid(9, configFor(48000.0, 2, 1, 0.01));
    invalid[0].sampleRate = 7999.0;
    invalid[1].sampleRate = nan;
    invalid[2].sampleRate = 768001.0;
    invalid[3].channels = 0;
    invalid[4].channels = 65;
    invalid[5].sidechainChannels = 65;
    invalid[6].maxLookaheadSeconds = -0.001;
    invalid[7].maxLookaheadSeconds = 0.51;
    invalid[8].maxLookaheadSeconds = nan;
    Compressor compressor;
    for (const Config& config : invalid) {
        KEEL_CHECK(!compressor.prepare(nrt, config));
    }
    KEEL_CHECK(!compressor.prepared());

    Settings settings;
    settings.lookaheadSeconds = 0.005f;
    settings.sidechainHighPassHz = 60.0f;
    const Signal input = programme(2, 30000, 48000.0, 21);
    const Signal key = programme(1, 30000, 48000.0, 22);
    Signal first = silence(2, 15000);
    Signal second = silence(2, 15000);
    Signal firstKey = silence(1, 15000);
    Signal secondKey = silence(1, 15000);
    for (std::size_t c = 0; c < 2; ++c) {
        std::copy_n(input[c].begin(), 15000, first[c].begin());
        std::copy_n(input[c].begin() + 15000, 15000, second[c].begin());
    }
    std::copy_n(key[0].begin(), 15000, firstKey[0].begin());
    std::copy_n(key[0].begin() + 15000, 15000, secondKey[0].begin());
    const std::uint32_t plan[] = {480};

    Compressor twin;
    for (Compressor* unit : {&compressor, &twin}) {
        KEEL_REQUIRE(unit->prepare(nrt, configFor(48000.0, 2, 1, 0.01)));
        unit->setSettings(settings);
        unit->reset();
        static_cast<void>(render(*unit, first, plan, {}, &firstKey));
    }
    for (const Config& config : invalid) {
        KEEL_CHECK(!compressor.prepare(nrt, config));
    }
    KEEL_CHECK_EQ(compressor.latency(), 240u);
    KEEL_CHECK_EQ(compressor.config().maxLookaheadSeconds, 0.01);
    KEEL_CHECK(render(compressor, second, plan, {}, &secondKey) == render(twin, second, plan, {}, &secondKey));

    // A new preparation re-clamps the settings to its own bounds.
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(8000.0, 1, 0, 0.002)));
    KEEL_CHECK_EQ(compressor.settings().lookaheadSeconds, 0.002f);
    KEEL_CHECK_EQ(compressor.latency(), 16u);
    KEEL_CHECK_EQ(compressor.position(), std::uint64_t{0});
}

KEEL_TEST(dsp_linked_compressor_non_finite_samples_count_as_silence_in_the_audio_and_the_key) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kRate = 48000.0;
    const Config config = configFor(kRate, 2, 2, 0.005);
    Settings settings;
    settings.detection = Detection::Rms;
    settings.sidechainHighPassHz = 200.0f;
    settings.lookaheadSeconds = 0.003f;
    settings.makeupDb = 6.0f;
    Signal input = programme(2, 24000, kRate, 31);
    Signal key = programme(2, 24000, kRate, 32);
    Signal zeroed = input;
    Signal zeroedKey = key;
    constexpr float kInfinity = std::numeric_limits<float>::infinity();
    const float nan = std::numeric_limits<float>::quiet_NaN();
    for (std::size_t n = 1000; n < 24000; n += 997) {
        input[n % 2][n] = (n & 4) != 0 ? nan : -kInfinity;
        zeroed[n % 2][n] = 0.0f;
        key[(n + 1) % 2][n + 3] = (n & 8) != 0 ? kInfinity : nan;
        zeroedKey[(n + 1) % 2][n + 3] = 0.0f;
    }
    const std::uint32_t plan[] = {256};
    Compressor poisoned;
    Compressor clean;
    for (Compressor* unit : {&poisoned, &clean}) {
        KEEL_REQUIRE(unit->prepare(nrt, config));
        unit->setSettings(settings);
        unit->reset();
    }
    const Signal fromPoison = render(poisoned, input, plan, {}, &key);
    const Signal fromZeros = render(clean, zeroed, plan, {}, &zeroedKey);
    KEEL_CHECK(fromPoison == fromZeros);
    KEEL_CHECK(std::all_of(fromPoison[0].begin(), fromPoison[0].end(), [](float x) { return std::isfinite(x); }));
    KEEL_CHECK(std::isfinite(poisoned.reduction().blockMaxDb));

    // Huge finite samples stay finite through a unity makeup: the key is limited to +120 dBFS.
    Compressor loud;
    KEEL_REQUIRE(loud.prepare(nrt, configFor(kRate, 1)));
    Settings unity;
    unity.releaseSeconds = 0.0f;
    loud.setSettings(unity);
    loud.reset();
    const Signal huge = constant(1, 512, -3.0e38f);
    const Signal output = render(loud, huge);
    KEEL_CHECK(std::all_of(output[0].begin(), output[0].end(), [](float x) { return std::isfinite(x) && x < 0.0f; }));
}

KEEL_TEST(dsp_linked_compressor_settings_clamp_to_their_ranges) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(8000.0, 1, 0, 0.1)));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Settings wild;
    wild.thresholdDb = nan;
    wild.ratio = nan;
    wild.kneeDb = nan;
    wild.attackSeconds = nan;
    wild.releaseSeconds = nan;
    wild.rmsSeconds = nan;
    wild.makeupDb = nan;
    wild.lookaheadSeconds = nan;
    wild.sidechainHighPassHz = nan;
    wild.detection = static_cast<Detection>(5);
    wild.link = static_cast<Link>(9);
    compressor.setSettings(wild);
    Settings low = compressor.settings();
    KEEL_CHECK_EQ(low.thresholdDb, dsp::GainReductionCurve::kMinThresholdDb);
    KEEL_CHECK_EQ(low.ratio, 1.0f);
    KEEL_CHECK_EQ(low.kneeDb, 0.0f);
    KEEL_CHECK_EQ(low.attackSeconds, 0.0f);
    KEEL_CHECK_EQ(low.releaseSeconds, 0.0f);
    KEEL_CHECK_EQ(low.rmsSeconds, dsp::LevelDetector::kMinRmsSeconds);
    KEEL_CHECK_EQ(low.makeupDb, Compressor::kMinMakeupDb);
    KEEL_CHECK_EQ(low.lookaheadSeconds, 0.0f);
    KEEL_CHECK_EQ(low.sidechainHighPassHz, 0.0f);
    KEEL_CHECK(low.detection == Detection::Peak);
    KEEL_CHECK(low.link == Link::Off);

    Settings high;
    high.thresholdDb = 100.0f;
    high.ratio = std::numeric_limits<float>::infinity();
    high.kneeDb = 99.0f;
    high.attackSeconds = 99.0f;
    high.releaseSeconds = 99.0f;
    high.rmsSeconds = 99.0f;
    high.makeupDb = 99.0f;
    high.lookaheadSeconds = 9.0f;
    high.sidechainHighPassHz = 99999.0f;
    compressor.setSettings(high);
    const Settings& clamped = compressor.settings();
    KEEL_CHECK_EQ(clamped.thresholdDb, dsp::GainReductionCurve::kMaxThresholdDb);
    KEEL_CHECK(std::isinf(clamped.ratio));
    KEEL_CHECK_EQ(clamped.kneeDb, dsp::GainReductionCurve::kMaxKneeDb);
    KEEL_CHECK_EQ(clamped.attackSeconds, dsp::LevelDetector::kMaxAttackSeconds);
    KEEL_CHECK_EQ(clamped.releaseSeconds, dsp::LevelDetector::kMaxReleaseSeconds);
    KEEL_CHECK_EQ(clamped.rmsSeconds, dsp::LevelDetector::kMaxRmsSeconds);
    KEEL_CHECK_EQ(clamped.makeupDb, Compressor::kMaxMakeupDb);
    KEEL_CHECK_EQ(clamped.lookaheadSeconds, 0.1f);
    KEEL_CHECK_EQ(clamped.sidechainHighPassHz, 3600.0f); // 0.45 of 8 kHz
    high.sidechainHighPassHz = 1.0f;
    compressor.setSettings(high);
    KEEL_CHECK_EQ(compressor.settings().sidechainHighPassHz, Compressor::kMinSidechainHz);

    // Both extremes process to finite output, and the lookahead lands on its bound.
    for (const Settings& settings : {wild, high}) {
        compressor.setSettings(settings);
        compressor.reset();
        const Signal output = render(compressor, programme(1, 16000, 8000.0, 41));
        KEEL_CHECK(std::all_of(output[0].begin(), output[0].end(), [](float x) { return std::isfinite(x); }));
    }
    KEEL_CHECK_EQ(compressor.latency(), 800u);
}

namespace {

// Realtime-annotated callers: Clang's effect analysis checks the unit's entry points through them.
void realtimeBlock(Compressor& compressor, const Settings& settings, const float* const* inputs,
                   float* const* outputs, const float* const* key, std::uint32_t frames) noexcept KEEL_RT {
    compressor.setSettings(settings);
    compressor.process(inputs, outputs, frames, key);
    static_cast<void>(compressor.reduction());
    static_cast<void>(compressor.reduction(1));
    static_cast<void>(compressor.latency());
}

void realtimeReset(Compressor& compressor) noexcept KEEL_RT { compressor.reset(); }

} // namespace

KEEL_TEST(dsp_linked_compressor_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    const base::NonRealtime nrt;
    Compressor compressor;
    KEEL_REQUIRE(compressor.prepare(nrt, configFor(48000.0, 2, 2, 0.02)));
    const Signal input = programme(2, 512, 48000.0, 51);
    const Signal key = programme(2, 512, 48000.0, 52);
    Signal output = silence(2, 512);
    const std::array<const float*, 2> in{input[0].data(), input[1].data()};
    const std::array<const float*, 2> keys{key[0].data(), key[1].data()};
    const std::array<float*, 2> out{output[0].data(), output[1].data()};
    Settings a;
    a.detection = Detection::Rms;
    a.sidechainHighPassHz = 120.0f;
    a.lookaheadSeconds = 0.01f;
    Settings b = a;
    b.link = Link::Mean;
    b.sidechainHighPassHz = 0.0f;
    b.lookaheadSeconds = 0.002f;
    b.thresholdDb = -40.0f;
    KEEL_CHECK_REALTIME_SAFE("LinkedCompressor reset, settings, process and readings", [&]() noexcept {
        realtimeReset(compressor);
        for (int block = 0; block < 64; ++block) {
            realtimeBlock(compressor, (block & 1) != 0 ? b : a, in.data(), out.data(),
                          (block % 3) == 0 ? keys.data() : nullptr, 512);
        }
    });
    KEEL_CHECK(std::isfinite(output[0][511]) && std::isfinite(output[1][511]));
}

// Why the key high-pass is a state-variable filter (docs/DYNAMICS.md section 6.6): at low cutoffs and
// high rates the float RBJ denominator's distance from the unit circle, 1 + a1 + a2, is smaller than
// the coefficients' rounding. The measurement feeds both forms a unit step for two seconds; the exact
// high-pass has decayed to nothing long before.
KEEL_TEST(dsp_linked_compressor_key_high_pass_form_keeps_low_cutoffs_where_the_rbj_biquad_loses_its_poles) {
    const rt::DenormalGuard denormals;
    constexpr double kInverseSqrt2 = 0.70710678118654752;
    double worstSvf = 0.0;
    for (const auto& [hz, rate] : {std::pair{10.0, 768000.0}, std::pair{10.0, 384000.0}, std::pair{20.0, 192000.0},
                                   std::pair{10.0, 96000.0}, std::pair{30.0, 48000.0}}) {
        const dsp::BiquadCoefficients rbj = dsp::BiquadCoefficients::highpass(hz, kInverseSqrt2, rate);
        const double w = 2.0 * std::numbers::pi * hz / rate;
        const double exactMargin = (2.0 - 2.0 * std::cos(w)) / (1.0 + std::sin(w) * kInverseSqrt2);
        const double floatMargin = 1.0 + static_cast<double>(rbj.a1) + static_cast<double>(rbj.a2);
        dsp::Biquad biquad;
        biquad.setCoefficients(rbj);
        const dsp::SvfCoefficients svf = dsp::SvfCoefficients::make(hz, kInverseSqrt2, rate);
        dsp::SvfState state;
        float biquadOut = 0.0f;
        float svfOut = 0.0f;
        double biquadLargestLate = 0.0;
        double svfLargestLate = 0.0;
        const auto frames = static_cast<std::size_t>(2.0 * rate);
        for (std::size_t n = 0; n < frames; ++n) {
            biquadOut = biquad.tick(1.0f);
            svfOut = dsp::svfTick(svf, state, 1.0f).hp;
            if (n >= frames / 2) {
                biquadLargestLate = std::max(biquadLargestLate, std::fabs(static_cast<double>(biquadOut)));
                svfLargestLate = std::max(svfLargestLate, std::fabs(static_cast<double>(svfOut)));
            }
        }
        worstSvf = std::max(worstSvf, svfLargestLate);
        std::printf("key high-pass %4.0f Hz at %6.0f Hz: 1 + a1 + a2 exact %.3e, float RBJ %.3e (%+.0f %%); step "
                    "response over the second second: RBJ biquad up to %.3e, SVF up to %.3e\n",
                    hz, rate, exactMargin, floatMargin, 100.0 * (floatMargin - exactMargin) / exactMargin,
                    biquadLargestLate, svfLargestLate);
    }
    KEEL_CHECK(worstSvf <= 1.0e-6);
}

KEEL_TEST(dsp_linked_compressor_lookahead_fade_lasts_its_seconds_at_every_rate) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P3): the fade's length computed at a fixed
    // 48 kHz passed every suite, which ran the fade at 44.1 kHz under block-plan relations only. A lookahead
    // change crossfades over kLookaheadFadeSeconds rounded up to whole control intervals. Measured here in the
    // audio: below the knee the gain is exactly 1, and a step to 0.4 at the frame the lookahead moves from 0
    // to 20 ms has the old delay read 0.4 and the new one 0 until the fade is long over, so the fade is the
    // run of frames from that tick to the first output of exactly 0 (where the smoothstep reaches 1).
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        Compressor compressor;
        KEEL_REQUIRE(compressor.prepare(nrt, configFor(rate, 1, 0, 0.02)));
        Settings settings;
        settings.thresholdDb = 0.0f;
        compressor.setSettings(settings);
        compressor.reset();
        constexpr std::uint64_t kChange = 3200; // on the control grid
        Signal input = silence(1, static_cast<std::size_t>(rate / 10.0));
        std::fill(input[0].begin() + static_cast<std::ptrdiff_t>(kChange), input[0].end(), 0.4f);
        settings.lookaheadSeconds = 0.02f;
        const Change changes[] = {{kChange, settings}};
        const std::uint32_t plan[] = {64};
        const Signal output = render(compressor, input, plan, changes);
        std::size_t end = kChange;
        while (end < output[0].size() && output[0][end] != 0.0f) {
            ++end;
        }
        const std::size_t measured = end - kChange + 1;
        const double intervals = std::ceil(Compressor::kLookaheadFadeSeconds * rate / Compressor::kControlInterval);
        const auto expected = static_cast<std::size_t>(intervals) * Compressor::kControlInterval;
        const double seconds = static_cast<double>(measured) / rate;
        const bool ok = output[0][kChange] > 0.39f && measured == expected && compressor.lookaheadFadeFrames() == expected &&
                        seconds >= Compressor::kLookaheadFadeSeconds &&
                        seconds < Compressor::kLookaheadFadeSeconds + Compressor::kControlInterval / rate;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: the fade lasts %zu frames, %.3f ms (expected %zu; lookaheadFadeFrames() %u)%s\n", rate,
                    measured, 1e3 * seconds, expected, compressor.lookaheadFadeFrames(), ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_linked_compressor_rate_dependent_settings_keep_their_hertz_and_seconds_at_every_rate) {
    // The cross-rate rule of docs/TESTING.md (the DSP library's OR-009 and OR-010, 2026-10-06), for what the
    // compressor derives from its rate beyond the detector's times, the fade and the lookahead's latency, which
    // their own tests hold at three rates. Each against a value worked out here:
    // - the key high-pass, a Butterworth, is 3.01 dB down at its corner: read as the reduction it takes away from
    //   a 200 Hz key at a 200 Hz corner, with an RMS detector of 0.2 s, no knee and a ratio of 10 000 (so the
    //   reduction follows the key's level decibel for decibel);
    // - the corner clamps to the lower of 20 kHz and 0.45 of the rate;
    // - a threshold change glides to 99 % in the same seconds at every rate, about 1.44 times kSmoothingSeconds;
    // - a lookahead beyond Config::maxLookaheadSeconds lands an impulse at that maximum, in frames of this rate.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    double glideAt48 = 0.0;
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        // The key high-pass's corner.
        const auto keyedReduction = [&](float highPassHz) {
            Compressor compressor;
            if (!compressor.prepare(nrt, configFor(rate, 1)).ok()) {
                return std::numeric_limits<double>::quiet_NaN();
            }
            Settings settings;
            settings.thresholdDb = -60.0f;
            settings.ratio = 10000.0f;
            settings.kneeDb = 0.0f;
            settings.attackSeconds = 0.0f;
            settings.releaseSeconds = 0.0f;
            settings.detection = Detection::Rms;
            settings.rmsSeconds = 0.2f;
            settings.sidechainHighPassHz = highPassHz;
            compressor.setSettings(settings);
            compressor.reset();
            const Signal output = render(compressor, sine(1, static_cast<std::size_t>(1.5 * rate), rate, 200.0, 0.5f));
            static_cast<void>(output);
            return static_cast<double>(compressor.reduction(0).currentDb);
        };
        const double open = keyedReduction(0.0f);
        const double filtered = keyedReduction(200.0f);
        const double cornerDb = filtered - open; // the reduction the high-pass took away
        const bool cornerOk = std::fabs(cornerDb + 3.0103) <= 0.1;

        // The corner's clamp.
        Compressor clamped;
        KEEL_REQUIRE(clamped.prepare(nrt, configFor(rate, 1)));
        Settings wide;
        wide.sidechainHighPassHz = 30000.0f;
        clamped.setSettings(wide);
        const double highest = std::min(static_cast<double>(Compressor::kMaxSidechainHz), Compressor::kMaxSidechainRatio * rate);
        const bool clampOk = std::fabs(static_cast<double>(clamped.settings().sidechainHighPassHz) - highest) <= 1e-3 * highest;

        // The settings glide: a constant key 14 dB over a hard threshold, attack and release 0, slope 1 (ratio
        // 10 000), so the reduction is the threshold's distance below the key; the threshold moves up 10 dB.
        Compressor glider;
        KEEL_REQUIRE(glider.prepare(nrt, configFor(rate, 1)));
        Settings level;
        level.thresholdDb = -20.0f;
        level.ratio = 10000.0f;
        level.kneeDb = 0.0f;
        level.attackSeconds = 0.0f;
        level.releaseSeconds = 0.0f;
        glider.setSettings(level);
        glider.reset();
        constexpr std::uint32_t kChange = 3200; // on the control grid
        const float start = [&] {
            for (std::uint32_t n = 0; n < kChange; ++n) {
                static_cast<void>(step(glider, 0.5f));
            }
            return glider.reduction(0).currentDb;
        }();
        level.thresholdDb = -10.0f;
        glider.setSettings(level);
        std::uint32_t frames = 0;
        float now = start;
        while (std::fabs(now - (start - 10.0f)) > 0.1f && frames < static_cast<std::uint32_t>(rate)) {
            static_cast<void>(step(glider, 0.5f));
            now = glider.reduction(0).currentDb;
            ++frames;
        }
        const double glide = static_cast<double>(frames) / rate;
        if (rate == 48000.0) {
            glideAt48 = glide;
        }
        const double coarseTick = Compressor::kControlInterval / 44100.0;
        const bool glideOk = std::fabs(glide - glideAt48) <= 2.0 * coarseTick &&
                             std::fabs(glide - 1.44 * static_cast<double>(Compressor::kSmoothingSeconds)) <= 0.1 * 1.44 *
                                                                                                      static_cast<double>(Compressor::kSmoothingSeconds);

        // The lookahead's maximum, in frames of this rate.
        Compressor ahead;
        KEEL_REQUIRE(ahead.prepare(nrt, configFor(rate, 1, 0, 0.02)));
        Settings late;
        late.thresholdDb = 0.0f;
        late.lookaheadSeconds = 0.05f; // more than the 20 ms prepared for
        ahead.setSettings(late);
        ahead.reset();
        Signal impulse = silence(1, static_cast<std::size_t>(0.1 * rate));
        impulse[0][100] = 0.5f;
        const Signal delayed = render(ahead, impulse, 64);
        const auto expected = static_cast<std::size_t>(std::floor(0.02 * rate + 0.5));
        const bool aheadOk = delayed[0].size() > 100 + expected && delayed[0][100 + expected] == 0.5f;

        const bool ok = cornerOk && clampOk && glideOk && aheadOk;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: key high-pass %.3f dB at its corner; corner clamped to %.0f Hz (expected %.0f); threshold "
                    "glide 99 %% in %.2f ms; 50 ms lookahead lands at %u frames (expected %zu)%s\n",
                    rate, cornerDb, static_cast<double>(clamped.settings().sidechainHighPassHz), highest, 1e3 * glide,
                    static_cast<unsigned>(ahead.latency()), expected, ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_linked_compressor_ratio_glides_per_sample_without_a_staircase) {
    // OR-009's property P4: a setting glides through its two smoothers at the ticks and ramps per sample in
    // between, so the gain reduction has no 32-frame staircase. The slope (1 - 1/ratio) held for 31 frames
    // and caught up on the 32nd passed every suite: the click detector sat far under its threshold. Here
    // the detector follows at once (attack and release 0) and the key is a constant 0.5, 14 dB over a hard
    // threshold, so the reduction is 14 dB times the slope, frame by frame. While the ratio glides from 2 to
    // 8, each control interval's 32 frame-to-frame steps must be equal to within a factor of 2 (a
    // staircase puts all of an interval's movement into one of them, a factor of 32).
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        Compressor compressor;
        KEEL_REQUIRE(compressor.prepare(nrt, configFor(rate, 1)));
        Settings settings;
        settings.thresholdDb = -20.0f;
        settings.kneeDb = 0.0f;
        settings.ratio = 2.0f;
        settings.attackSeconds = 0.0f;
        settings.releaseSeconds = 0.0f;
        compressor.setSettings(settings);
        compressor.reset();
        constexpr std::uint32_t kChange = 960; // on the control grid
        const auto total = kChange + static_cast<std::uint32_t>(0.2 * rate);
        std::vector<float> reading(total, 0.0f);
        for (std::uint32_t n = 0; n < total; ++n) {
            if (n == kChange) {
                settings.ratio = 8.0f;
                compressor.setSettings(settings);
            }
            static_cast<void>(step(compressor, 0.5f));
            reading[n] = compressor.reduction(0).currentDb;
        }
        // The glide's middle, where every interval moves the slope by far more than its rounding: from 10 to 60
        // intervals after the change (the two 50 ms stages settle in about 72 ms).
        double worstRatio = 0.0;
        std::uint32_t still = 0;
        const std::uint32_t interval = Compressor::kControlInterval;
        for (std::uint32_t start = kChange + 10 * interval; start < kChange + 60 * interval; start += interval) {
            double largest = 0.0;
            double sum = 0.0;
            for (std::uint32_t n = start; n < start + interval; ++n) {
                const double move = std::fabs(static_cast<double>(reading[n]) - static_cast<double>(reading[n - 1]));
                largest = std::max(largest, move);
                sum += move;
            }
            still += sum > 0.0 ? 0u : 1u;
            worstRatio = std::max(worstRatio, sum > 0.0 ? largest / (sum / interval) : 0.0);
        }
        // 14.0 dB over the threshold: 7.0 dB of reduction at ratio 2, 12.2 dB at ratio 8.
        const bool ok = still == 0 && worstRatio <= 2.0 && reading[total - 1] > reading[kChange - 1] + 4.0f;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: reduction %.3f dB at ratio 2, %.3f dB at ratio 8; in the glide the largest step of an "
                    "interval is at most %.3f x its mean, %u intervals still%s\n",
                    rate, static_cast<double>(reading[kChange - 1]), static_cast<double>(reading[total - 1]), worstRatio,
                    still, ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}
