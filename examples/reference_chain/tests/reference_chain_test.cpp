// Mathematical verification of the reference chain through the offline host (ROADMAP M3):
// sawtooth harmonics against theory, filter magnitude responses against the analytic transfer
// functions, sample-accurate gain ramps, block-partition independence, and bit-identical output
// in realtime and offline modes.

#include <keel/dsp/conversions.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/examples/reference_chain.hpp>
#include <keel/processor/instance.hpp>
#include <keel/render/block_plan.hpp>
#include <keel/render/golden.hpp>
#include <keel/render/renderer.hpp>
#include <keel/render/timeline.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <complex>
#include <cstdio>
#include <memory>
#include <numbers>
#include <vector>

using namespace keel;
using keel::base::Frames;
using keel::base::NonRealtime;
using keel::examples::ReferenceChain;
using keel::render::AudioFile;
using keel::render::BlockPlan;
using keel::render::RenderOptions;
using keel::render::RenderStats;
using keel::render::Timeline;

namespace {

constexpr double kRate = 48000.0;
constexpr Frames kMax = 512;
constexpr std::uint32_t kN = 4096;       // analysis length; tones sit on exact bins
constexpr std::int64_t kSettle = 9600;   // 200 ms: every smoother has converged

struct Rig {
    NonRealtime nrt;
    processor::HostLink link;
    std::unique_ptr<processor::Instance> instance;
    processor::BusConfig bus;

    explicit Rig(processor::RenderMode mode = processor::RenderMode::Offline,
                 audio::ChannelLayout layout = audio::ChannelLayout::stereo())
        : instance(processor::Instance::create<ReferenceChain>(nrt, link)), bus{layout, true} {
        processor::Configure configure;
        configure.sampleRate = kRate;
        configure.maxFrames = kMax;
        configure.buses = std::span<const processor::BusConfig>(&bus, 1);
        configure.mode = mode;
        configure.nrt = &nrt;
        // Evaluated unconditionally: KEEL_ASSERT compiles to nothing in Release builds.
        ready = instance->configure(configure).ok() && instance->activate().ok();
    }

    bool ready = false;

    [[nodiscard]] std::uint32_t index(params::Id id) const { return instance->parameters().indexOf(id).value_or(0); }
};

struct Settings {
    float waveform = 1.0f; // Saw
    float frequency = 220.0f;
    float gainDb = 0.0f;
    float cutoff = 20000.0f;
    float q = 0.70710678f;
    float mode = 0.0f; // Off
};

Timeline timelineFor(const Rig& rig, const Settings& s) {
    Timeline timeline;
    timeline.point(0, rig.index(ReferenceChain::kWaveformId), s.waveform);
    timeline.point(0, rig.index(ReferenceChain::kFrequencyId), s.frequency);
    timeline.point(0, rig.index(ReferenceChain::kGainId), s.gainDb);
    timeline.point(0, rig.index(ReferenceChain::kCutoffId), s.cutoff);
    timeline.point(0, rig.index(ReferenceChain::kResonanceId), s.q);
    timeline.point(0, rig.index(ReferenceChain::kModeId), s.mode);
    return timeline;
}

AudioFile renderChain(Rig& rig, const BlockPlan& plan, Timeline timeline, std::int64_t frames, RenderStats* statsOut = nullptr) {
    timeline.sort();
    RenderOptions options;
    options.realtimeCheck = true;
    AudioFile input;
    AudioFile output;
    RenderStats stats;
    std::string error;
    if (!rig.ready) {
        std::printf("rig not ready: configure or activate failed\n");
        return output;
    }
    const bool ok = render::render(*rig.instance, plan, timeline, options, input, frames, output, stats, error);
    if (!ok) {
        std::printf("render failed: %s\n", error.c_str());
        return AudioFile{};
    }
    if (statsOut != nullptr) {
        *statsOut = stats;
    }
    return output;
}

/// Magnitude spectrum of kN frames starting at `offset`, normalised so a full-scale sine reads 1.
std::vector<float> spectrum(const NonRealtime& nrt, const AudioFile& audio, std::int64_t offset, std::uint32_t channel = 0) {
    dsp::RealFft fft(nrt, kN);
    std::vector<dsp::Complex> bins(fft.bins());
    std::span<const float> signal(audio.channels[channel].data() + offset, kN);
    fft.forward(signal, bins);
    std::vector<float> magnitude(bins.size());
    for (std::size_t k = 0; k < bins.size(); ++k) {
        magnitude[k] = 2.0f * std::sqrt(bins[k].magnitudeSquared()) / static_cast<float>(kN);
    }
    return magnitude;
}

float decibels(float magnitude) { return dsp::magnitudeToDecibels(magnitude); }

/// sinc^4(f / sampleRate): the cubic B-spline kernel behind the polyBLEP correction.
float kernelResponse(double hz) {
    const double x = std::numbers::pi * hz / kRate;
    const double sinc = std::sin(x) / x;
    return static_cast<float>(sinc * sinc * sinc * sinc);
}

/// Analytic magnitude of the trapezoidal state-variable filter: the bilinear transform of the
/// second-order prototype with the cutoff prewarped, evaluated at s = j tan(pi f / fs) / tan(pi fc / fs).
float svfMagnitude(ReferenceChain::FilterMode mode, double hz, double cutoff, double q) {
    const std::complex<double> s(0.0, std::tan(std::numbers::pi * hz / kRate) / std::tan(std::numbers::pi * cutoff / kRate));
    const std::complex<double> denominator = s * s + s / q + 1.0;
    std::complex<double> numerator;
    switch (mode) {
    case ReferenceChain::FilterMode::LowPass: numerator = 1.0; break;
    case ReferenceChain::FilterMode::BandPass: numerator = s; break;
    case ReferenceChain::FilterMode::HighPass: numerator = s * s; break;
    case ReferenceChain::FilterMode::Off: return 1.0f;
    }
    return static_cast<float>(std::abs(numerator / denominator));
}

double binFrequency(std::uint32_t bin) { return kRate * bin / kN; }

} // namespace

KEEL_TEST(reference_chain_saw_harmonics_match_theory_through_the_host) {
    Rig rig;
    constexpr std::uint32_t cycles = 32; // 375 Hz
    Settings settings;
    settings.frequency = static_cast<float>(binFrequency(cycles));
    const AudioFile out = renderChain(rig, BlockPlan::fixed(kMax), timelineFor(rig, settings), kSettle + kN);
    KEEL_REQUIRE_EQ(out.numChannels(), 2u);
    KEEL_CHECK(out.channels[0] == out.channels[1]); // the same signal on every channel

    const std::vector<float> magnitude = spectrum(rig.nrt, out, kSettle);
    const float fundamental = magnitude[cycles];
    KEEL_CHECK_NEAR(fundamental, 2.0f / dsp::kPi * kernelResponse(binFrequency(cycles)), 0.01f);
    float worst = 0.0f;
    for (std::uint32_t k = 2; k <= 32; ++k) {
        const float expected = 2.0f / dsp::kPi / static_cast<float>(k) * kernelResponse(binFrequency(cycles * k));
        worst = std::fmax(worst, std::fabs(decibels(magnitude[cycles * k]) - decibels(expected)));
    }
    std::printf("reference chain saw harmonics to 12 kHz: worst %.3f dB from theory\n", static_cast<double>(worst));
    KEEL_CHECK(worst < 0.15f);
    KEEL_CHECK(decibels(magnitude[cycles + 1]) - decibels(fundamental) < -60.0f); // nothing between harmonics
}

KEEL_TEST(reference_chain_filter_responses_match_the_analytic_transfer_functions) {
    constexpr double cutoff = 1000.0;
    constexpr double q = 2.0;
    struct Probe {
        ReferenceChain::FilterMode mode;
        std::uint32_t bin;
    };
    const Probe probes[] = {
        {ReferenceChain::FilterMode::LowPass, 16},  {ReferenceChain::FilterMode::LowPass, 64},
        {ReferenceChain::FilterMode::LowPass, 85},  {ReferenceChain::FilterMode::LowPass, 128},
        {ReferenceChain::FilterMode::LowPass, 256}, {ReferenceChain::FilterMode::BandPass, 85},
        {ReferenceChain::FilterMode::BandPass, 256}, {ReferenceChain::FilterMode::HighPass, 32},
        {ReferenceChain::FilterMode::HighPass, 85}, {ReferenceChain::FilterMode::HighPass, 512},
    };
    float worst = 0.0f;
    for (const Probe& probe : probes) {
        Rig rig;
        Settings settings;
        settings.waveform = 0.0f; // Sine
        settings.frequency = static_cast<float>(binFrequency(probe.bin));
        settings.cutoff = static_cast<float>(cutoff);
        settings.q = static_cast<float>(q);
        settings.mode = static_cast<float>(probe.mode);
        const AudioFile out = renderChain(rig, BlockPlan::fixed(kMax), timelineFor(rig, settings), kSettle + kN);
        const std::vector<float> magnitude = spectrum(rig.nrt, out, kSettle);
        const float expected = svfMagnitude(probe.mode, binFrequency(probe.bin), cutoff, q);
        const float deviation = std::fabs(decibels(magnitude[probe.bin]) - decibels(expected));
        worst = std::fmax(worst, deviation);
        std::printf("svf mode %d at %.1f Hz: %.3f dB (analytic %.3f dB)\n", static_cast<int>(probe.mode),
                    binFrequency(probe.bin), static_cast<double>(decibels(magnitude[probe.bin])),
                    static_cast<double>(decibels(expected)));
    }
    KEEL_CHECK(worst < 0.1f);
}

KEEL_TEST(reference_chain_gain_ramps_are_sample_accurate) {
    constexpr std::int64_t kFrames = 30000;
    constexpr std::int64_t kPoint = 20005; // between two control ticks
    constexpr float kTargetDb = -12.0f;
    constexpr Frames kRampFrames = 480; // 10 ms Linear smoothing at 48 kHz
    Settings settings;
    settings.waveform = 0.0f; // Sine
    settings.frequency = 440.0f;

    Rig plain;
    const AudioFile reference = renderChain(plain, BlockPlan::fixed(kMax), timelineFor(plain, settings), kFrames);
    Rig ramped;
    Timeline timeline = timelineFor(ramped, settings);
    timeline.point(kPoint, ramped.index(ReferenceChain::kGainId), kTargetDb);
    const AudioFile out = renderChain(ramped, BlockPlan::fixed(kMax), timeline, kFrames);

    const std::vector<float>& a = reference.channels[0];
    const std::vector<float>& b = out.channels[0];
    // Untouched before the point.
    bool sameBefore = true;
    for (std::int64_t f = 0; f < kPoint; ++f) {
        sameBefore = sameBefore && a[static_cast<std::size_t>(f)] == b[static_cast<std::size_t>(f)];
    }
    KEEL_CHECK(sameBefore);
    // The ramp starts at the first control tick at or after the point, which is still the old
    // value: the first frame that differs is the one after it ...
    std::int64_t first = -1;
    for (std::int64_t f = kPoint; f < kFrames; ++f) {
        if (a[static_cast<std::size_t>(f)] != b[static_cast<std::size_t>(f)]) {
            first = f;
            break;
        }
    }
    KEEL_REQUIRE(first > kPoint);
    const std::int64_t start = first - 1;
    KEEL_CHECK(start % ReferenceChain::kControlInterval == 0);
    KEEL_CHECK(start - kPoint < ReferenceChain::kControlInterval);
    // ... and ramps linearly in dB from that tick, reaching the target exactly the smoothing time
    // after it (ADR-0007, amended 2026-09-30: a smoothed lane never steps; it starts each run where
    // it is and reaches the tick's value at the next tick). Until then it arrived one interval
    // early, by stepping the first tick's share into the lane at the tick ...
    float worst = 0.0f;
    for (std::int64_t f = start; f < start + kRampFrames; ++f) {
        const float progress = static_cast<float>(f - start) / static_cast<float>(kRampFrames);
        const float gainDb = kTargetDb * (progress < 1.0f ? progress : 1.0f);
        const float expected = a[static_cast<std::size_t>(f)] * dsp::dbToGain(gainDb);
        worst = std::fmax(worst, std::fabs(b[static_cast<std::size_t>(f)] - expected));
    }
    std::printf("gain ramp: starts at %lld (point %lld), worst deviation %.2e\n", static_cast<long long>(start),
                static_cast<long long>(kPoint), static_cast<double>(worst));
    KEEL_CHECK(worst < 2.0e-3f);
    // ... and holds the target afterwards.
    float worstAfter = 0.0f;
    for (std::int64_t f = start + kRampFrames; f < kFrames; ++f) {
        const float expected = a[static_cast<std::size_t>(f)] * dsp::dbToGain(kTargetDb);
        worstAfter = std::fmax(worstAfter, std::fabs(b[static_cast<std::size_t>(f)] - expected));
    }
    KEEL_CHECK(worstAfter < 1.0e-5f);
}

KEEL_TEST(reference_chain_output_is_independent_of_the_block_plan_and_the_render_mode) {
    constexpr std::int64_t kFrames = 60000;
    Settings settings;
    settings.frequency = 440.0f;
    settings.cutoff = 2000.0f;
    settings.q = 2.0f;
    settings.mode = 1.0f; // Low-pass
    const auto timelineWithMoves = [&](const Rig& rig) {
        Timeline timeline = timelineFor(rig, settings);
        timeline.point(20005, rig.index(ReferenceChain::kGainId), -6.0f);
        timeline.point(30001, rig.index(ReferenceChain::kCutoffId), 500.0f);
        timeline.point(40000, rig.index(ReferenceChain::kWaveformId), 2.0f); // Pulse
        timeline.point(45000, rig.index(ReferenceChain::kModeId), 3.0f);     // High-pass
        timeline.point(50000, rig.index(ReferenceChain::kFrequencyId), 1000.0f);
        return timeline;
    };

    Rig reference;
    RenderStats stats;
    const AudioFile expected = renderChain(reference, BlockPlan::fixed(kMax), timelineWithMoves(reference), kFrames, &stats);
    KEEL_CHECK_EQ(stats.rtViolations, 0u);
    KEEL_CHECK_EQ(stats.allocations, 0u);
    KEEL_CHECK_EQ(stats.nonFiniteSamples, 0u);
    KEEL_CHECK(stats.peak > 0.1f);

    const BlockPlan plans[] = {
        BlockPlan::fixed(1),
        BlockPlan::fixed(37),
        BlockPlan::sequence({1, 7, 64, 100, 512, 3, 0, 31}),
        BlockPlan::random(1, kMax, 7),
        BlockPlan::pathological(kMax),
    };
    for (const BlockPlan& plan : plans) {
        Rig rig;
        const AudioFile actual = renderChain(rig, plan, timelineWithMoves(rig), kFrames);
        const render::Comparison comparison = render::compare(actual, expected, render::Tolerance::exact());
        if (!comparison.equal) {
            std::printf("plan %s: %s\n", plan.describe().c_str(), comparison.describe().c_str());
        }
        KEEL_CHECK(comparison.equal);
    }

    Rig realtime(processor::RenderMode::Realtime);
    const AudioFile live = renderChain(realtime, BlockPlan::fixed(kMax), timelineWithMoves(realtime), kFrames);
    KEEL_CHECK(render::compare(live, expected, render::Tolerance::exact()).equal);

    Rig mono(processor::RenderMode::Offline, audio::ChannelLayout::mono());
    const AudioFile single = renderChain(mono, BlockPlan::fixed(kMax), timelineWithMoves(mono), kFrames);
    KEEL_REQUIRE_EQ(single.numChannels(), 1u);
    KEEL_CHECK(single.channels[0] == expected.channels[0]);
}
