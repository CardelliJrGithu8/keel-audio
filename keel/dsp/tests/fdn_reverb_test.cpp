#include <keel/base/rt_guard.hpp>
#include <keel/dsp/fdn_reverb.hpp>
#include <keel/dsp/noise.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/rt/denormals.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <limits>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

using namespace keel;

namespace {

using Reverb = dsp::FdnReverb;
using Settings = dsp::FdnReverbSettings;
using Config = dsp::FdnReverbConfig;

struct Stereo {
    std::vector<float> left;
    std::vector<float> right;
    explicit Stereo(std::size_t frames = 0) : left(frames, 0.0f), right(frames, 0.0f) {}
    [[nodiscard]] std::size_t frames() const noexcept { return left.size(); }
    [[nodiscard]] bool operator==(const Stereo& other) const = default;
};

struct Change {
    std::uint64_t frame;
    Settings settings;
};

enum class Aliasing : std::uint8_t { None, InPlace, Crossed };

Config configFor(double sampleRate, std::uint32_t lines) {
    Config config;
    config.sampleRate = sampleRate;
    config.lineCount = lines;
    config.maxFrames = 4096;
    return config;
}

// Processes `input` in blocks cycling through `plan` (zero-frame calls included) and splits blocks
// at every change, so each setSettings() lands on the same absolute frame whatever the plan.
Stereo render(Reverb& reverb, const Stereo& input, std::span<const std::uint32_t> plan,
              std::span<const Change> changes = {}, Aliasing aliasing = Aliasing::None) {
    Stereo output = aliasing == Aliasing::None ? Stereo(input.frames()) : input;
    if (aliasing == Aliasing::Crossed) {
        std::swap(output.left, output.right);
    }
    const std::uint64_t total = input.frames();
    std::uint64_t frame = 0;
    std::size_t block = 0;
    std::size_t change = 0;
    while (frame < total) {
        while (change < changes.size() && changes[change].frame <= frame) {
            reverb.setSettings(changes[change].settings);
            ++change;
        }
        const std::uint64_t limit = change < changes.size() ? std::min(total, changes[change].frame) : total;
        const auto frames = static_cast<std::uint32_t>(std::min<std::uint64_t>(plan[block++ % plan.size()], limit - frame));
        if (aliasing == Aliasing::None) {
            reverb.process(input.left.data() + frame, input.right.data() + frame, output.left.data() + frame,
                           output.right.data() + frame, frames);
        } else if (aliasing == Aliasing::InPlace) {
            reverb.process(output.left.data() + frame, output.right.data() + frame, output.left.data() + frame,
                           output.right.data() + frame, frames);
        } else {
            // The left input lives in the right buffer and the right input in the left one; the
            // left output overwrites the left input's buffer and the right output the right's.
            reverb.process(output.right.data() + frame, output.left.data() + frame, output.right.data() + frame,
                           output.left.data() + frame, frames);
        }
        frame += frames;
    }
    if (aliasing == Aliasing::Crossed) {
        std::swap(output.left, output.right);
    }
    return output;
}

Stereo noise(std::size_t frames, std::uint64_t seed, float gain) {
    const dsp::WhiteNoise left(seed, 0);
    const dsp::WhiteNoise right(seed, 1);
    Stereo signal(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        signal.left[i] = gain * left.at(static_cast<std::int64_t>(i));
        signal.right[i] = gain * right.at(static_cast<std::int64_t>(i));
    }
    return signal;
}

bool isPrime(std::uint32_t value) {
    if (value < 2) {
        return false;
    }
    for (std::uint32_t divisor = 2; divisor * divisor <= value; ++divisor) {
        if (value % divisor == 0) {
            return false;
        }
    }
    return true;
}

double meanSquare(const std::vector<float>& samples, std::size_t begin, std::size_t end) {
    double sum = 0.0;
    for (std::size_t i = begin; i < end; ++i) {
        sum += static_cast<double>(samples[i]) * static_cast<double>(samples[i]);
    }
    return sum / static_cast<double>(end - begin);
}

bool allFinite(const Stereo& signal) {
    const auto finite = [](float x) { return std::isfinite(x); };
    return std::all_of(signal.left.begin(), signal.left.end(), finite) &&
           std::all_of(signal.right.begin(), signal.right.end(), finite);
}

double sumOfNominalLengths(double sampleRate, std::uint32_t lines, double size) {
    double sum = 0.0;
    for (std::uint32_t line = 0; line < lines; ++line) {
        const double where = static_cast<double>(line) / static_cast<double>(lines - 1);
        sum += size * Reverb::kShortestLineSeconds *
               std::pow(Reverb::kLongestLineSeconds / Reverb::kShortestLineSeconds, where) * sampleRate;
    }
    return sum;
}

// A click is a discontinuity: an isolated outlier in the signal's sample-to-sample difference or in
// its second difference. Each difference is compared with its own RMS level over the surrounding
// 20 ms, the two samples on either side left out so that a click cannot raise its own reference. A
// smooth signal stays within a few times that level whatever its spectrum (a sinusoid within sqrt 2,
// Gaussian noise beyond 8 times about once in 10^15 samples), which includes the pitch shifts a delay
// network accumulates pass after pass while its lengths move; a step of height s adds s to one
// sample of the second difference. Differences below 1e-6 (-120 dB) are ignored.
constexpr double kClickThreshold = 8.0;
constexpr std::size_t kClickRadius = 480;
constexpr double kClickFloor = 1.0e-6;

struct ClickReport {
    std::size_t clicks = 0;   ///< samples flagged
    std::size_t first = 0;    ///< frame of the first one
    double worstFirst = 0.0;  ///< largest first difference over its local RMS
    double worstSecond = 0.0; ///< largest second difference over its local RMS
};

double difference(const std::vector<float>& y, std::size_t i, int order) {
    if (order == 1) {
        return i >= 1 ? static_cast<double>(y[i]) - static_cast<double>(y[i - 1]) : 0.0;
    }
    return i >= 2 ? static_cast<double>(y[i]) - 2.0 * static_cast<double>(y[i - 1]) + static_cast<double>(y[i - 2])
                  : 0.0;
}

std::vector<double> differenceEnergyPrefix(const std::vector<float>& y, int order) {
    std::vector<double> prefix(y.size() + 1, 0.0);
    for (std::size_t i = 0; i < y.size(); ++i) {
        const double d = difference(y, i, order);
        prefix[i + 1] = prefix[i] + d * d;
    }
    return prefix;
}

double localRms(const std::vector<double>& prefix, std::size_t i) {
    const std::size_t size = prefix.size() - 1;
    const std::size_t lo = i > kClickRadius ? i - kClickRadius : 0;
    const std::size_t hi = std::min(size, i + kClickRadius + 1);
    const std::size_t skipLo = std::max(lo, i >= 2 ? i - 2 : std::size_t{0});
    const std::size_t skipHi = std::min(hi, i + 3);
    const double sum = (prefix[hi] - prefix[lo]) - (prefix[skipHi] - prefix[skipLo]);
    const auto count = static_cast<double>((hi - lo) - (skipHi - skipLo));
    return std::sqrt(std::max(sum, 0.0) / count);
}

ClickReport findClicks(const std::vector<float>& y) {
    const std::vector<double> firstEnergy = differenceEnergyPrefix(y, 1);
    const std::vector<double> secondEnergy = differenceEnergyPrefix(y, 2);
    ClickReport report;
    for (std::size_t i = 2; i < y.size(); ++i) {
        bool flagged = false;
        const double first = std::fabs(difference(y, i, 1));
        if (first > kClickFloor) {
            const double reference = localRms(firstEnergy, i);
            report.worstFirst = std::max(report.worstFirst, first / reference);
            flagged = flagged || first > kClickThreshold * reference;
        }
        const double second = std::fabs(difference(y, i, 2));
        if (second > kClickFloor) {
            const double reference = localRms(secondEnergy, i);
            report.worstSecond = std::max(report.worstSecond, second / reference);
            flagged = flagged || second > kClickThreshold * reference;
        }
        if (flagged) {
            report.first = report.clicks == 0 ? i : report.first;
            ++report.clicks;
        }
    }
    return report;
}

// Realtime-annotated callers: Clang's effect analysis checks the unit's entry points through them.
void realtimeBlock(Reverb& reverb, const Settings& settings, const float* in, float* outLeft, float* outRight,
                   std::uint32_t frames) noexcept KEEL_RT {
    reverb.setSettings(settings);
    reverb.process(in, in, outLeft, outRight, frames);
    static_cast<void>(reverb.tailSeconds());
    static_cast<void>(reverb.storedEnergy());
}

void realtimeReset(Reverb& reverb) noexcept KEEL_RT { reverb.reset(); }

} // namespace

KEEL_TEST(dsp_fdn_reverb_prepare_validates_and_lengths_are_distinct_primes) {
    const base::NonRealtime nrt;
    Reverb reverb;
    KEEL_CHECK(!reverb.prepared());
    std::vector<Config> invalid(11, configFor(48000.0, 8));
    invalid[0].sampleRate = 0.5 * Reverb::kMinSampleRate;
    invalid[1].sampleRate = std::numeric_limits<double>::quiet_NaN();
    invalid[2].sampleRate = std::numeric_limits<double>::infinity();
    invalid[9].sampleRate = 0.0;
    invalid[10].sampleRate = -48000.0;
    invalid[3].lineCount = 12;
    invalid[4].maxFrames = 0;
    invalid[5].maxSize = 2.5;
    invalid[6].maxSize = 0.2;
    invalid[7].maxPreDelaySeconds = -0.01;
    invalid[8].maxPreDelaySeconds = 2.5;
    for (const Config& config : invalid) {
        const base::Status refused = reverb.prepare(nrt, config);
        KEEL_CHECK(!refused && refused.error().is(base::BaseError::InvalidArgument));
    }
    KEEL_CHECK(!reverb.prepared());

    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const std::uint32_t lines : {8u, 16u}) {
            KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, lines)));
            for (const float size : {0.25f, 1.0f, 2.0f}) {
                Settings settings;
                settings.size = size;
                reverb.setSettings(settings);
                reverb.reset();
                std::uint32_t previous = 0;
                for (std::uint32_t line = 0; line < lines; ++line) {
                    const std::uint32_t length = reverb.lineLengthTarget(line);
                    const double nominal =
                        static_cast<double>(size) * Reverb::kShortestLineSeconds *
                        std::pow(Reverb::kLongestLineSeconds / Reverb::kShortestLineSeconds,
                                 static_cast<double>(line) / static_cast<double>(lines - 1)) *
                        rate;
                    KEEL_CHECK(isPrime(length));
                    KEEL_CHECK(length > previous);
                    KEEL_CHECK(std::fabs(static_cast<double>(length) - nominal) <= 0.02 * nominal + 8.0);
                    previous = length;
                }
                KEEL_CHECK_EQ(reverb.lineLengthTarget(lines), 0u);
            }
            std::vector<std::uint32_t> diffusers;
            for (std::uint32_t channel = 0; channel < 2; ++channel) {
                for (std::uint32_t stage = 0; stage < Reverb::kDiffuserStages; ++stage) {
                    diffusers.push_back(reverb.diffuserLength(channel, stage));
                    KEEL_CHECK(isPrime(diffusers.back()));
                }
            }
            std::sort(diffusers.begin(), diffusers.end());
            KEEL_CHECK(std::adjacent_find(diffusers.begin(), diffusers.end()) == diffusers.end());
            KEEL_CHECK_EQ(reverb.diffuserLength(2, 0), 0u);
        }
    }

    // A failed preparation leaves a prepared unit exactly where it was.
    Reverb first;
    Reverb twin;
    KEEL_REQUIRE(first.prepare(nrt, configFor(48000.0, 8)));
    KEEL_REQUIRE(twin.prepare(nrt, configFor(48000.0, 8)));
    const Stereo input = noise(9000, 3, 0.5f);
    const std::uint32_t plan[] = {512};
    static_cast<void>(render(first, input, plan));
    static_cast<void>(render(twin, input, plan));
    Config bad = configFor(48000.0, 8);
    bad.lineCount = 3;
    KEEL_CHECK(!twin.prepare(nrt, bad));
    KEEL_CHECK(render(first, input, plan) == render(twin, input, plan));

    Reverb clamped;
    KEEL_REQUIRE(clamped.prepare(nrt, configFor(48000.0, 8)));
    const float nan = std::numeric_limits<float>::quiet_NaN();
    Settings wild;
    wild.decaySeconds = nan;
    wild.highDecayRatio = 7.0f;
    wild.dampingHz = 1.0e9f;
    wild.size = -3.0f;
    wild.preDelaySeconds = 99.0f;
    wild.diffusion = std::numeric_limits<float>::infinity();
    wild.modulationDepth = -1.0f;
    wild.modulationHz = 1.0e3f;
    wild.width = nan;
    clamped.setSettings(wild);
    const Settings& got = clamped.settings();
    KEEL_CHECK_EQ(got.decaySeconds, Reverb::kMinDecaySeconds);
    KEEL_CHECK_EQ(got.highDecayRatio, 1.0f);
    KEEL_CHECK_EQ(got.dampingHz, Reverb::kMaxDampingHz);
    KEEL_CHECK_EQ(got.size, Reverb::kMinSize);
    KEEL_CHECK_EQ(got.preDelaySeconds, 0.5f);
    KEEL_CHECK_EQ(got.diffusion, 1.0f);
    KEEL_CHECK_EQ(got.modulationDepth, 0.0f);
    KEEL_CHECK_EQ(got.modulationHz, Reverb::kMaxModulationHz);
    KEEL_CHECK_EQ(got.width, 0.0f);
    KEEL_CHECK(std::isfinite(clamped.tailSeconds()));
    wild.freeze = true;
    clamped.setSettings(wild);
    KEEL_CHECK(std::isinf(clamped.tailSeconds()));
    KEEL_CHECK_EQ(Reverb::latency(), 0u);

    // The geometry the documentation quotes: 48 kHz, 8 lines, size 1.
    Reverb shown;
    KEEL_REQUIRE(shown.prepare(nrt, configFor(48000.0, 8)));
    std::printf("fdn geometry at 48 kHz, 8 lines, size 1: line lengths");
    for (std::uint32_t line = 0; line < 8; ++line) {
        std::printf(" %u", shown.lineLengthTarget(line));
    }
    for (std::uint32_t channel = 0; channel < 2; ++channel) {
        std::printf(channel == 0 ? "; diffusers left" : ", right");
        for (std::uint32_t stage = 0; stage < Reverb::kDiffuserStages; ++stage) {
            std::printf(" %u", shown.diffuserLength(channel, stage));
        }
    }
    for (std::uint32_t channel = 0; channel < 2; ++channel) {
        std::printf(channel == 0 ? "; output tap offsets left" : ", right");
        for (std::uint32_t line = 0; line < 8; ++line) {
            std::printf(" %u", shown.outputTapOffset(channel, line));
        }
    }
    std::printf("\n");
}

KEEL_TEST(dsp_fdn_reverb_is_defined_at_every_rate_a_host_can_deliver) {
    // Cardelli's Synthesizer accepts hosts from 1 kHz to 2 MHz and asked, 2026-12-05, for a reverb defined at any
    // rate the formats deliver, where the Config used to refuse everything outside 8 to 384 kHz. From 1 Hz to
    // 2 MHz, for 8 and 16 lines: prepare() succeeds; every line is a prime, longer than the line before and at least
    // the modulation allpass's centre plus three frames - the floor that keeps every read, Hermite taps included,
    // behind the write of its frame; diffusers are distinct primes; noise and the silence after it stay finite and
    // bounded, the tail falls, and the output is bit-identical for two block plans. At the audio rates of this
    // window lines lie within 2 % (plus 8 frames) of their nominal lengths. Above the 2^30-frame line or pre-delay
    // prepare() refuses with Capacity, before allocating, and leaves the unit as it was.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    for (const double rate : {1.0, 50.0, 1000.0, 4000.0, 768000.0, 2000000.0}) {
        for (const std::uint32_t lines : {8u, 16u}) {
            Config config = configFor(rate, lines);
            config.maxFrames = 1024;
            Reverb reverb;
            const bool prepared = static_cast<bool>(reverb.prepare(nrt, config));
            KEEL_CHECK(prepared);
            if (!prepared) {
                ++failures;
                continue;
            }
            const auto floor =
                static_cast<std::uint32_t>(std::ceil(Reverb::kMaxModulationSeconds * rate)) + 1u + 3u;
            std::uint32_t shortest = 0;
            std::uint32_t longest = 0;
            bool lengthsOk = true;
            for (const float size : {0.25f, 2.0f}) {
                Settings settings;
                settings.size = size;
                reverb.setSettings(settings);
                reverb.reset();
                std::uint32_t previous = 0;
                for (std::uint32_t line = 0; line < lines; ++line) {
                    const std::uint32_t length = reverb.lineLengthTarget(line);
                    const double nominal =
                        static_cast<double>(size) * Reverb::kShortestLineSeconds *
                        std::pow(Reverb::kLongestLineSeconds / Reverb::kShortestLineSeconds,
                                 static_cast<double>(line) / static_cast<double>(lines - 1)) *
                        rate;
                    lengthsOk = lengthsOk && isPrime(length) && length > previous && length >= floor;
                    if (rate >= 768000.0) {
                        lengthsOk = lengthsOk && std::fabs(static_cast<double>(length) - nominal) <= 0.02 * nominal + 8.0;
                    }
                    previous = length;
                }
                shortest = size == 0.25f ? reverb.lineLengthTarget(0) : shortest;
                longest = size == 2.0f ? previous : longest;
            }
            std::vector<std::uint32_t> diffusers;
            for (std::uint32_t channel = 0; channel < 2; ++channel) {
                for (std::uint32_t stage = 0; stage < Reverb::kDiffuserStages; ++stage) {
                    diffusers.push_back(reverb.diffuserLength(channel, stage));
                    lengthsOk = lengthsOk && isPrime(diffusers.back());
                }
            }
            std::sort(diffusers.begin(), diffusers.end());
            lengthsOk = lengthsOk && std::adjacent_find(diffusers.begin(), diffusers.end()) == diffusers.end();

            // Noise for a quarter of a second (at least 256 frames), then silence for a second and a quarter (at
            // least 4096 frames), at the fastest, deepest modulation and a 0.5 s decay.
            Settings settings;
            settings.decaySeconds = 0.5f;
            settings.modulationDepth = 1.0f;
            settings.modulationHz = Reverb::kMaxModulationHz;
            settings.preDelaySeconds = 0.05f;
            const auto inputFrames = std::max<std::size_t>(256, static_cast<std::size_t>(0.25 * rate));
            const auto silenceFrames = std::max<std::size_t>(4096, static_cast<std::size_t>(1.25 * rate));
            Stereo input = noise(inputFrames + silenceFrames, 7, 0.5f);
            for (std::size_t i = inputFrames; i < input.frames(); ++i) {
                input.left[i] = 0.0f;
                input.right[i] = 0.0f;
            }
            reverb.setSettings(settings);
            reverb.reset();
            const std::uint32_t whole[] = {1024};
            const Stereo output = render(reverb, input, whole);
            reverb.setSettings(settings);
            reverb.reset();
            const std::uint32_t ragged[] = {1, 7, 0, 33, 1000};
            const bool samePlan = render(reverb, input, ragged) == output;
            float peak = 0.0f;
            for (std::size_t i = 0; i < output.frames(); ++i) {
                peak = std::max({peak, std::fabs(output.left[i]), std::fabs(output.right[i])});
            }
            const std::size_t quarter = silenceFrames / 4;
            const double early = meanSquare(output.left, inputFrames, inputFrames + quarter) +
                                 meanSquare(output.right, inputFrames, inputFrames + quarter);
            const double late = meanSquare(output.left, output.frames() - quarter, output.frames()) +
                                meanSquare(output.right, output.frames() - quarter, output.frames());
            const double fallDb = late > 0.0 ? 10.0 * std::log10(early / late) : 999.0;
            const bool ok = lengthsOk && allFinite(output) && peak < 50.0f && early > 0.0 && fallDb >= 30.0 && samePlan;
            failures += ok ? 0u : 1u;
            std::printf("    %8.0f Hz, %2u lines: lines %u (size 0.25) to %u (size 2) frames, floor %u; peak %.3f; tail "
                        "falls %.1f dB over the silence; plans %s; %zu bytes%s\n",
                        rate, lines, shortest, longest, floor, static_cast<double>(peak), fallDb,
                        samePlan ? "identical" : "DIFFER", reverb.memoryBytes(), ok ? "" : "  <- FAILS");
        }
    }

    // The memory the header quotes: 16 lines, maxSize 2, a 2 s pre-delay.
    for (const double rate : {48000.0, 192000.0, 2000000.0}) {
        Config largest = configFor(rate, 16);
        largest.maxSize = 2.0;
        largest.maxPreDelaySeconds = 2.0;
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, largest));
        std::printf("    %8.0f Hz, 16 lines, maxSize 2, 2 s pre-delay: %zu bytes\n", rate, reverb.memoryBytes());
    }

    // Past 2^30 frames: Capacity, nothing allocated, the previous preparation kept.
    Reverb kept;
    KEEL_REQUIRE(kept.prepare(nrt, configFor(48000.0, 8)));
    const std::size_t keptBytes = kept.memoryBytes();
    const std::uint64_t countBefore = base::alignedAllocationCount();
    for (const double rate : {1.0e10, 1.0e300}) {
        // No pre-delay, so the lines alone exceed the limit (a pre-delay would be refused first).
        Config longLines = configFor(rate, 8);
        longLines.maxPreDelaySeconds = 0.0;
        const base::Status refused = kept.prepare(nrt, longLines);
        KEEL_CHECK(!refused);
        KEEL_CHECK(!refused && refused.error().is(base::BaseError::Capacity));
    }
    Config longPreDelay = configFor(1.0e9, 8);
    longPreDelay.maxSize = 0.25;
    longPreDelay.maxPreDelaySeconds = 2.0;
    const base::Status refusedPreDelay = kept.prepare(nrt, longPreDelay);
    KEEL_CHECK(!refusedPreDelay && refusedPreDelay.error().is(base::BaseError::Capacity));
    KEEL_CHECK_EQ(base::alignedAllocationCount(), countBefore);
    KEEL_CHECK_EQ(kept.memoryBytes(), keptBytes);
    KEEL_CHECK_EQ(kept.config().sampleRate, 48000.0);
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_fdn_reverb_impulse_arrives_through_the_shortest_path_and_decays) {
    // At 44.1, 48 and 96 kHz (the DSP library's OR-009, property P3: a rate-dependent path checked at 48 kHz
    // alone passes a rate fixed at 48 kHz).
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    for (const auto& [rate, lines] : {std::pair{44100.0, 8u}, std::pair{44100.0, 16u}, std::pair{48000.0, 8u},
                                      std::pair{48000.0, 16u}, std::pair{96000.0, 8u}, std::pair{96000.0, 16u}}) {
        const auto tenth = static_cast<std::size_t>(rate / 10.0);
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, lines)));
        Settings settings;
        settings.decaySeconds = 1.0f;
        reverb.setSettings(settings);
        reverb.reset();
        Stereo input(30 * tenth);
        input.left[0] = 1.0f;
        const std::uint32_t plan[] = {512};
        const Stereo output = render(reverb, input, plan);
        KEEL_CHECK(allFinite(output));
        // The earliest path to each output: the pre-delay's three-frame offset, the diffusers'
        // feed-forward terms (no delay), and the line whose length plus that output's tap offset is
        // the smallest. A left-only impulse reaches every line, so no two lines' injections cancel.
        std::size_t expectedLeft = std::numeric_limits<std::size_t>::max();
        std::size_t expectedRight = expectedLeft;
        for (std::uint32_t line = 0; line < lines; ++line) {
            const std::size_t length = reverb.lineLengthTarget(line);
            expectedLeft = std::min<std::size_t>(expectedLeft, length + reverb.outputTapOffset(0, line) + 3);
            expectedRight = std::min<std::size_t>(expectedRight, length + reverb.outputTapOffset(1, line) + 3);
            KEEL_CHECK(reverb.outputTapOffset(0, line) != reverb.outputTapOffset(1, line));
        }
        KEEL_CHECK_EQ(reverb.outputTapOffset(0, lines), 0u);
        const auto sounding = [](float x) { return x != 0.0f; };
        const auto arrivalLeft = static_cast<std::size_t>(
            std::find_if(output.left.begin(), output.left.end(), sounding) - output.left.begin());
        const auto arrivalRight = static_cast<std::size_t>(
            std::find_if(output.right.begin(), output.right.end(), sounding) - output.right.begin());
        KEEL_CHECK_EQ(arrivalLeft, expectedLeft);
        KEEL_CHECK_EQ(arrivalRight, expectedRight);
        // Every 100 ms window after the build-up is quieter than the one before, and the level at
        // 2.5 s is more than 100 dB under the level at 0.25 s (a 1 s decay falls 135 dB in 2.25 s).
        std::size_t rises = 0;
        for (std::size_t window = 2; window + 1 < 29; ++window) {
            const double now = meanSquare(output.left, window * tenth, (window + 1) * tenth);
            const double next = meanSquare(output.left, (window + 1) * tenth, (window + 2) * tenth);
            rises += next >= now ? 1 : 0;
        }
        KEEL_CHECK_EQ(rises, 0u);
        const double early = meanSquare(output.left, 5 * tenth / 2, 7 * tenth / 2);
        const double late = meanSquare(output.left, 25 * tenth, 26 * tenth);
        KEEL_CHECK(10.0 * std::log10(early / std::max(late, 1.0e-300)) > 100.0);
    }
}

namespace {

/// The first non-zero sample of each output after an impulse at frame `at` of the left input, in seconds from it.
std::pair<double, double> arrival(Reverb& reverb, double rate, const Settings& settings, std::size_t at, std::size_t frames) {
    reverb.setSettings(settings);
    reverb.reset();
    Stereo input(frames);
    input.left[at] = 1.0f;
    const std::uint32_t plan[] = {512};
    const Stereo output = render(reverb, input, plan);
    const auto first = [&](const std::vector<float>& out) {
        for (std::size_t n = at; n < out.size(); ++n) {
            if (out[n] != 0.0f) {
                return static_cast<double>(n - at) / rate;
            }
        }
        return -1.0;
    };
    return {first(output.left), first(output.right)};
}

} // namespace

KEEL_TEST(dsp_fdn_reverb_lengths_and_delays_keep_their_seconds_at_every_rate) {
    // The cross-rate rule of docs/TESTING.md, which the DSP library's OR-010 (2026-10-06) found unmet here: the
    // three-rate arrival test above reads its expectation from lineLengthTarget() and outputTapOffset(), so it
    // agrees with any length the reverb gives itself. Here every length and delay is in seconds, at 44.1, 48 and
    // 96 kHz, against a value worked out from the public constants, or against the same reverb at 48 kHz within
    // the samples a prime length rounds by:
    // - the first arrival lies between the shortest line plus the shortest tap and the shortest line plus the
    //   longest (kShortestLineSeconds x size + [kMinOutputTapSeconds, kMaxOutputTapSeconds]), size 1 and 2, and
    //   within 0.3 ms of 48 kHz's;
    // - a 0.4 s pre-delay moves it by 0.4 s, to the sample - which also needs the pre-delay's memory sized for
    //   this rate's frames, and size 2 the lines';
    // - every line's and diffuser's length within a few samples of 48 kHz's in seconds, and the tail estimate
    //   within 5 ms of 48 kHz's: it counts each diffuser about fifteen times (its path and 1.5 times its ring-down),
    //   so a diffuser's prime a few samples off moves it by a millisecond or two, where the lengths' part of it
    //   (0.24 s of 1.74) read at a rate fixed at 48 kHz moves it by 21 ms at 44.1 kHz and 240 ms at 96 kHz;
    // - the damping frequency clamps to the lower of 20 kHz and 0.45 of the rate.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    std::pair<double, double> at48[3] = {};
    double tailAt48 = 0.0;
    Reverb reference;
    KEEL_REQUIRE(reference.prepare(nrt, configFor(48000.0, 16)));
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        bool ok = true;
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, 16)));
        Settings settings;
        settings.decaySeconds = 1.0f;
        settings.modulationDepth = 0.0f;
        const float sizes[] = {1.0f, 2.0f};
        double ownFirst = 0.0; // this rate's left arrival at size 1, without pre-delay
        for (std::size_t i = 0; i < 2; ++i) {
            settings.size = sizes[i];
            settings.preDelaySeconds = 0.0f;
            const auto [left, right] = arrival(reverb, rate, settings, 100, static_cast<std::size_t>(0.3 * rate));
            const double shortest = Reverb::kShortestLineSeconds * static_cast<double>(sizes[i]);
            const double slack = 8.0 / rate; // the pre-delay's three frames, and a prime above the shortest length
            for (const double a : {left, right}) {
                ok = ok && a >= shortest + Reverb::kMinOutputTapSeconds - slack && a <= shortest + Reverb::kMaxOutputTapSeconds + slack;
            }
            if (rate == 48000.0) {
                at48[i] = {left, right};
            }
            if (i == 0) {
                ownFirst = left;
            }
            ok = ok && std::fabs(left - at48[i].first) <= 3e-4 && std::fabs(right - at48[i].second) <= 3e-4;
            std::printf("    %5.0f Hz, size %.0f: first arrival %.3f ms left, %.3f ms right (48 kHz: %.3f, %.3f)\n", rate,
                        static_cast<double>(sizes[i]), 1e3 * left, 1e3 * right, 1e3 * at48[i].first, 1e3 * at48[i].second);
        }
        settings.size = 1.0f;
        settings.preDelaySeconds = 0.4f;
        const double shift = arrival(reverb, rate, settings, 100, static_cast<std::size_t>(0.7 * rate)).first - ownFirst;
        ok = ok && std::fabs(shift - 0.4) <= 0.5 / rate + 1e-9; // the pre-delay is its seconds rounded to a frame
        // Lengths in seconds against 48 kHz's, within what a prime length rounds by: a line's prime is a gap of up to
        // about 30 samples from its target at these lengths, a diffuser's up to about 8.
        double worstLine = 0.0;
        for (std::uint32_t line = 0; line < 16; ++line) {
            worstLine = std::max(worstLine, std::fabs(static_cast<double>(reverb.lineLengthTarget(line)) / rate -
                                                       static_cast<double>(reference.lineLengthTarget(line)) / 48000.0));
        }
        double worstDiffuser = 0.0;
        for (std::uint32_t channel = 0; channel < 2; ++channel) {
            for (std::uint32_t stage = 0; stage < Reverb::kDiffuserStages; ++stage) {
                worstDiffuser = std::max(worstDiffuser,
                                         std::fabs(static_cast<double>(reverb.diffuserLength(channel, stage)) / rate -
                                                   static_cast<double>(reference.diffuserLength(channel, stage)) / 48000.0));
            }
        }
        ok = ok && worstLine <= 1e-3 && worstDiffuser <= 2.5e-4;
        settings.preDelaySeconds = 0.0f;
        reverb.setSettings(settings);
        const double tail = reverb.tailSeconds();
        if (rate == 48000.0) {
            tailAt48 = tail;
        }
        ok = ok && std::fabs(tail - tailAt48) <= 5e-3;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: a 0.4 s pre-delay moves the arrival %.4f s; lines within %.1f us and diffusers within %.1f us "
                    "of 48 kHz's; tail estimate %.4f s (48 kHz %.4f)%s\n",
                    rate, shift, 1e6 * worstLine, 1e6 * worstDiffuser, tail, tailAt48, ok ? "" : "  <- FAILS");
    }
    // The damping frequency's clamp.
    // Below 222 Hz the upper bound, 0.45 fs, is under the lower one and wins.
    for (const double rate : {1.0, 100.0, 1000.0, 8000.0, 32000.0, 44100.0, 48000.0, 2000000.0}) {
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, 8)));
        Settings bright;
        bright.dampingHz = Reverb::kMaxDampingHz;
        reverb.setSettings(bright);
        const double expected = std::min(static_cast<double>(Reverb::kMaxDampingHz), 0.45 * rate);
        const bool ok = std::fabs(static_cast<double>(reverb.settings().dampingHz) - expected) <= 1e-3 * expected;
        failures += ok ? 0u : 1u;
        std::printf("    %7.0f Hz: damping asked for %.0f Hz is %.2f Hz (expected %.2f)%s\n", rate,
                    static_cast<double>(Reverb::kMaxDampingHz), static_cast<double>(reverb.settings().dampingHz), expected,
                    ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_fdn_reverb_a_pre_delay_change_glides_over_its_seconds_at_every_rate) {
    // kLengthSmoothingSeconds at 44.1, 48 and 96 kHz, read from the output alone. A rate fixed at 48 kHz in the
    // lengths' coefficient survived every test before this one (the cross-rate fault run, 2026-10-07). A
    // pre-delay moved by 12.5 ms - little enough that kMaxLengthSlew never limits it - approaches its new
    // length as 1 - 0.01^(t / kLengthSmoothingSeconds) of the way t after the control tick that takes it
    // (fdn_reverb.hpp). An impulse leaves the pre-delay when the read point n - d(n) reaches it, and arrives
    // the network's fixed path later, so its arrival less an undelayed impulse's is the pre-delay d at the
    // moment it left. A fractional d reads through a four-point Hermite interpolator, whose newest tap is two
    // frames ahead of the read position, so the first non-zero sample comes one to two frames early (an
    // integer d reads its frame exactly): the miss lies in (-2, 0] frames - reading the expectation at the
    // instant that early sample gives only moves it toward 0 - and the window allows a quarter of a frame
    // beyond either end. A rate fixed at 48 kHz makes the glide 8.8 % slow at 44.1 kHz (16 frames short at
    // 0.1 s) and twice as fast at 96 kHz.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double kStep = 0.0125;
    const std::uint32_t change = 3200; // on the control grid
    std::uint32_t failures = 0;
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, 8)));
        Settings settings;
        settings.decaySeconds = 0.5f;
        settings.modulationDepth = 0.0f;
        const double path = arrival(reverb, rate, settings, 100, static_cast<std::size_t>(0.2 * rate)).first;
        KEEL_REQUIRE(path > 0.0);
        bool within = true;
        std::uint32_t reads = 0;
        double misses[5] = {};
        for (const double sent : {0.02, 0.06, 0.12, 0.2, 0.3}) {
            // A fresh run: no pre-delay from reset, the move at `change`, the impulse `sent` after it.
            settings.preDelaySeconds = 0.0f;
            reverb.setSettings(settings);
            reverb.reset();
            const auto at = static_cast<std::size_t>(change) + static_cast<std::size_t>(std::floor(sent * rate + 0.5));
            const auto frames = at + static_cast<std::size_t>((kStep + path + 0.01) * rate);
            Stereo input(frames);
            input.left[at] = 1.0f;
            Settings moved = settings;
            moved.preDelaySeconds = static_cast<float>(kStep);
            const Change changes[] = {{change, moved}};
            const std::uint32_t plan[] = {512};
            const Stereo output = render(reverb, input, plan, changes);
            std::size_t first = at;
            while (first < frames && output.left[first] == 0.0f) {
                ++first;
            }
            if (first == frames) {
                continue;
            }
            const double delay = static_cast<double>(first - at) / rate - path;           // d when it left, seconds
            const double left = static_cast<double>(first - change) / rate - path;       // when it left, after the move
            const double expected = kStep * (1.0 - std::pow(0.01, left / Reverb::kLengthSmoothingSeconds));
            misses[reads] = (delay - expected) * rate;
            within = within && misses[reads] >= -2.25 && misses[reads] <= 0.25;
            ++reads;
        }
        const bool ok = reads == 5 && within;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: a %.1f ms pre-delay move read at 5 instants is off 1 - 0.01^(t / %.1f s) by %+.2f %+.2f "
                    "%+.2f %+.2f %+.2f frames%s\n",
                    rate, 1e3 * kStep, Reverb::kLengthSmoothingSeconds, misses[0], misses[1], misses[2], misses[3], misses[4],
                    ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_fdn_reverb_modulation_keeps_its_depth_rate_and_glide_in_seconds_at_every_rate) {
    // The cross-rate rule for the modulation, read through modulationCoefficient(m): the first-order allpass
    // (k + z^-1) / (1 + k z^-1) delays low frequencies by d = (1 - k) / (1 + k) samples, so (d - its rest) / rate
    // is the excursion in seconds.
    // - At depth 0 the allpass rests at ceil(kMaxModulationSeconds x rate) + 1 samples (fdn_reverb.hpp), which
    //   keeps its delay above a sample however far it swings.
    // - At depth 1 the excursion swings kMaxModulationSeconds each way, to 1 %.
    // - Each line's sine runs at modulationHz within +/-15 % (fdn_reverb.hpp), with the same period at every
    //   rate to within 2 ms over a second (the spread comes from the seed, not the rate).
    // - The depth glides through a smoother of kSmoothingSeconds at the 99 % convention: depth 0 to 1 is
    //   1 - 0.01^(t / kSmoothingSeconds) of the way t after the tick it lands on, read as the ratio of the swing
    //   to the swing of the same reverb kept at depth 1 throughout, where that swing is over a fifth of its peak.
    const base::NonRealtime nrt;
    std::uint32_t failures = 0;
    std::vector<double> periodAt48;
    for (const double rate : {48000.0, 44100.0, 96000.0}) {
        constexpr std::uint32_t kLines = 8;
        constexpr std::uint32_t kModulated = kLines / 2;
        const auto frames = static_cast<std::uint32_t>(1.5 * rate);
        const std::uint32_t change = 6400; // on the control grid
        // The allpass delay d(n) of each modulated line, for a reverb gliding from depth 0 and one held at depth 1.
        const auto trace = [&](bool glide, std::vector<double>& rest) {
            std::vector<std::vector<double>> swing(kModulated, std::vector<double>(frames, 0.0));
            Reverb reverb;
            if (!reverb.prepare(nrt, configFor(rate, kLines)).ok()) {
                return swing;
            }
            Settings settings;
            settings.modulationHz = Reverb::kMaxModulationHz;
            settings.modulationDepth = glide ? 0.0f : 1.0f;
            reverb.setSettings(settings);
            reverb.reset();
            const float silence = 0.0f;
            float left = 0.0f;
            float right = 0.0f;
            for (std::uint32_t n = 0; n < frames; ++n) {
                if (glide && n == change) {
                    for (std::uint32_t m = 0; m < kModulated; ++m) {
                        const double k = static_cast<double>(reverb.modulationCoefficient(m));
                        rest[m] = (1.0 - k) / (1.0 + k); // depth 0: the allpass at rest
                    }
                    settings.modulationDepth = 1.0f;
                    reverb.setSettings(settings);
                }
                reverb.process(&silence, &silence, &left, &right, 1);
                for (std::uint32_t m = 0; m < kModulated; ++m) {
                    const double k = static_cast<double>(reverb.modulationCoefficient(m));
                    swing[m][n] = (1.0 - k) / (1.0 + k);
                }
            }
            return swing;
        };
        std::vector<double> rest(kModulated, 0.0);
        std::vector<double> unused(kModulated, 0.0);
        const std::vector<std::vector<double>> gliding = trace(true, rest);
        const std::vector<std::vector<double>> held = trace(false, unused);
        bool ok = true;
        const double restExpected = std::ceil(Reverb::kMaxModulationSeconds * rate) + 1.0;
        double worstRest = 0.0;
        double widest = 0.0;
        double worstGlide = 0.0;
        std::uint32_t glideReads = 0;
        std::vector<double> periods;
        for (std::uint32_t m = 0; m < kModulated; ++m) {
            worstRest = std::max(worstRest, std::fabs(rest[m] - restExpected));
            // The held reverb's swing about the rest, in seconds, over its last second.
            double top = 0.0;
            std::vector<double> crossings;
            for (std::uint32_t n = frames - static_cast<std::uint32_t>(rate); n < frames; ++n) {
                const double now = (held[m][n] - rest[m]) / rate;
                const double before = (held[m][n - 1] - rest[m]) / rate;
                top = std::max(top, std::fabs(now));
                if ((before < 0.0) != (now < 0.0)) {
                    crossings.push_back(static_cast<double>(n) / rate);
                }
            }
            widest = std::max(widest, std::fabs(top - Reverb::kMaxModulationSeconds) / Reverb::kMaxModulationSeconds);
            const double period = crossings.size() >= 3
                                      ? 2.0 * (crossings.back() - crossings.front()) / static_cast<double>(crossings.size() - 1)
                                      : 0.0;
            periods.push_back(period);
            const double hz = static_cast<double>(Reverb::kMaxModulationHz);
            ok = ok && period >= 1.0 / (1.15 * hz) - 2e-3 && period <= 1.0 / (0.85 * hz) + 2e-3;
            // The depth glide: the gliding swing over the held one, where the held one is large enough to divide by.
            for (const double t : {0.02, 0.04, 0.08}) {
                const auto n = change + static_cast<std::uint32_t>(std::floor(t * rate + 0.5));
                const double heldSwing = held[m][n] - rest[m];
                if (std::fabs(heldSwing) < 0.2 * Reverb::kMaxModulationSeconds * rate) {
                    continue;
                }
                const double depth = (gliding[m][n] - rest[m]) / heldSwing;
                const double expected = 1.0 - std::pow(0.01, t / static_cast<double>(Reverb::kSmoothingSeconds));
                worstGlide = std::max(worstGlide, std::fabs(depth - expected));
                ++glideReads;
            }
        }
        if (rate == 48000.0) {
            periodAt48 = periods;
        }
        for (std::uint32_t m = 0; m < kModulated; ++m) {
            ok = ok && std::fabs(periods[m] - periodAt48[m]) <= 2e-3;
        }
        ok = ok && worstRest <= 1e-4 && widest <= 0.01 && glideReads >= 4 && worstGlide <= 0.03;
        failures += ok ? 0u : 1u;
        std::printf("    %5.0f Hz: rest within %.1e of %.0f samples; swing off kMaxModulationSeconds by at most %.2f %%; periods "
                    "%.2f %.2f %.2f %.2f ms; depth glide off 1 - 0.01^(t / %.2f s) by at most %.4f over %u reads%s\n",
                    rate, worstRest, restExpected, 100.0 * widest, 1e3 * periods[0], 1e3 * periods[1],
                    1e3 * periods[2], 1e3 * periods[3], static_cast<double>(Reverb::kSmoothingSeconds), worstGlide, glideReads,
                    ok ? "" : "  <- FAILS");
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_fdn_reverb_output_taps_lie_the_same_seconds_from_the_heads_at_every_rate) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P3): output-tap offsets computed in samples
    // at a fixed 48 kHz passed every suite, because every check that reads them ran at 48 kHz, and the
    // arrival test above reads the offsets back from the reverb, so it agrees with whatever they are. Each
    // offset, in seconds, lies in [kMinOutputTapSeconds, kMaxOutputTapSeconds] and is the same at every rate
    // to within the half sample each rate rounds to.
    const base::NonRealtime nrt;
    std::uint32_t failures = 0;
    for (const std::uint32_t lines : {8u, 16u}) {
        Reverb at48;
        KEEL_REQUIRE(at48.prepare(nrt, configFor(48000.0, lines)));
        for (const double rate : {44100.0, 48000.0, 96000.0}) {
            Reverb reverb;
            KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, lines)));
            double worst = 0.0;
            bool inside = true;
            for (std::uint32_t channel = 0; channel < 2; ++channel) {
                for (std::uint32_t line = 0; line < lines; ++line) {
                    const double seconds = static_cast<double>(reverb.outputTapOffset(channel, line)) / rate;
                    const double reference = static_cast<double>(at48.outputTapOffset(channel, line)) / 48000.0;
                    worst = std::max(worst, std::fabs(seconds - reference));
                    inside = inside && seconds >= Reverb::kMinOutputTapSeconds - 0.5 / rate &&
                             seconds <= Reverb::kMaxOutputTapSeconds + 0.5 / rate;
                }
            }
            const bool ok = inside && worst <= 0.5 / rate + 0.5 / 48000.0;
            failures += ok ? 0u : 1u;
            std::printf("    %2u lines at %5.0f Hz: taps %u to %u frames; the furthest from 48 kHz's in seconds %.2f us%s\n",
                        lines, rate, reverb.outputTapOffset(0, 0), reverb.outputTapOffset(1, lines - 1), 1e6 * worst,
                        ok ? "" : "  <- FAILS");
        }
    }
    KEEL_CHECK_EQ(failures, 0u);
}

KEEL_TEST(dsp_fdn_reverb_sixty_seconds_at_extreme_settings_stay_bounded_and_finite) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Settings loose;
    loose.decaySeconds = Reverb::kMaxDecaySeconds;
    loose.highDecayRatio = 1.0f;
    loose.dampingHz = Reverb::kMaxDampingHz;
    loose.size = Reverb::kMinSize;
    loose.diffusion = 1.0f;
    loose.modulationDepth = 1.0f;
    loose.modulationHz = Reverb::kMaxModulationHz;
    loose.width = 1.0f;
    Settings large = loose;
    large.size = Reverb::kMaxSizeLimit;
    large.preDelaySeconds = 0.5f;
    Settings dark = loose;
    dark.highDecayRatio = Reverb::kMinHighDecayRatio;
    dark.dampingHz = Reverb::kMinDampingHz;
    dark.size = 1.0f;
    dark.modulationHz = Reverb::kMinModulationHz;
    Settings tight;
    tight.decaySeconds = Reverb::kMinDecaySeconds;
    tight.highDecayRatio = Reverb::kMinHighDecayRatio;
    tight.dampingHz = Reverb::kMinDampingHz;
    tight.size = Reverb::kMinSize;
    tight.diffusion = 0.0f;
    tight.modulationDepth = 0.0f;
    tight.modulationHz = Reverb::kMinModulationHz;
    tight.width = 0.0f;
    struct Case {
        const char* name;
        double rate;
        std::uint32_t lines;
        Settings settings;
        bool randomise;
    };
    const std::array<Case, 6> cases{{
        {"longest decay, smallest size, fastest modulation, 8 lines", 48000.0, 8, loose, false},
        {"longest decay, smallest size, fastest modulation, 16 lines", 48000.0, 16, loose, false},
        {"longest decay, largest size and pre-delay, 8 lines at 96 kHz", 96000.0, 8, large, false},
        {"longest decay, darkest damping, slowest modulation, 8 lines at 44.1 kHz", 44100.0, 8, dark, false},
        {"every setting at its minimum, 8 lines", 48000.0, 8, tight, false},
        {"random settings (freeze included) every 250 ms, 16 lines", 48000.0, 16, loose, true},
    }};
    for (const Case& test : cases) {
        const auto second = static_cast<std::size_t>(test.rate);
        const std::size_t frames = 60 * second;
        // Repeating 5 s cycles: 2 s of full-scale noise, 2 s of full-scale impulses every 250 ms, 1 s silent.
        Stereo input(frames);
        const dsp::WhiteNoise left(11, 0);
        const dsp::WhiteNoise right(11, 1);
        for (std::size_t i = 0; i < frames; ++i) {
            const std::size_t cycle = i % (5 * second);
            if (cycle < 2 * second) {
                input.left[i] = left.at(static_cast<std::int64_t>(i));
                input.right[i] = right.at(static_cast<std::int64_t>(i));
            } else if (cycle < 4 * second && cycle % (second / 4) == 0) {
                input.left[i] = 1.0f;
                input.right[i] = -1.0f;
            }
        }
        std::vector<Change> changes;
        if (test.randomise) {
            dsp::Pcg32 rng(17, 3);
            for (std::size_t at = 0; at < frames; at += second / 4) {
                Settings s;
                s.decaySeconds = Reverb::kMinDecaySeconds + (Reverb::kMaxDecaySeconds - Reverb::kMinDecaySeconds) * rng.unit();
                s.highDecayRatio = Reverb::kMinHighDecayRatio + (1.0f - Reverb::kMinHighDecayRatio) * rng.unit();
                s.dampingHz = Reverb::kMinDampingHz + (Reverb::kMaxDampingHz - Reverb::kMinDampingHz) * rng.unit();
                s.size = Reverb::kMinSize + (Reverb::kMaxSizeLimit - Reverb::kMinSize) * rng.unit();
                s.preDelaySeconds = 0.5f * rng.unit();
                s.diffusion = rng.unit();
                s.modulationDepth = rng.unit();
                s.modulationHz = Reverb::kMinModulationHz + (Reverb::kMaxModulationHz - Reverb::kMinModulationHz) * rng.unit();
                s.width = rng.unit();
                s.freeze = rng.unit() < 0.2f;
                changes.push_back({at, s});
            }
        }
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(test.rate, test.lines)));
        reverb.setSettings(test.settings);
        reverb.reset();
        const std::uint32_t plan[] = {1024};
        const Stereo output = render(reverb, input, plan, changes);
        double loudest = 0.0;
        double peak = 0.0;
        for (std::size_t start = 0; start < frames; start += second) {
            loudest = std::max({loudest, meanSquare(output.left, start, start + second),
                                meanSquare(output.right, start, start + second)});
        }
        for (std::size_t i = 0; i < frames; ++i) {
            peak = std::max({peak, static_cast<double>(std::fabs(output.left[i])),
                             static_cast<double>(std::fabs(output.right[i]))});
        }
        // Steady-state bound for a lossy orthogonal network: unit-energy injection of the two
        // inputs' power (1/3 each for uniform noise) accumulates to (2/3) / (2 beta) in the rings,
        // beta = ln(1000) / (rate T60) per sample, and a unit-norm output tap reads that energy
        // spread over the sum of the line lengths. Bursts and damping only lower it.
        const double size = test.randomise ? static_cast<double>(Reverb::kMinSize) : static_cast<double>(test.settings.size);
        const double decay = test.randomise ? static_cast<double>(Reverb::kMaxDecaySeconds)
                                            : static_cast<double>(test.settings.decaySeconds);
        const double gain =
            std::max(1.0, test.rate * decay / (2.0 * 6.907755278982137 * sumOfNominalLengths(test.rate, test.lines, size)));
        const double predicted = std::sqrt(2.0 / 3.0 * gain);
        std::printf("fdn stability: %s: loudest 1 s RMS %.3f, peak %.3f, steady-state prediction %.3f\n", test.name,
                    std::sqrt(loudest), peak, predicted);
        KEEL_CHECK(allFinite(output));
        KEEL_CHECK(std::sqrt(loudest) <= 2.0 * predicted);
        KEEL_CHECK(peak <= 8.0 * predicted);
    }
}

KEEL_TEST(dsp_fdn_reverb_freeze_holds_the_tail_within_half_a_decibel_for_thirty_seconds) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr std::size_t second = 48000;
    for (const std::uint32_t lines : {8u, 16u}) {
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(48000.0, lines)));
        Settings settings;
        settings.decaySeconds = 3.0f;
        settings.dampingHz = 5000.0f;
        settings.modulationDepth = 1.0f;
        settings.modulationHz = 2.0f;
        reverb.setSettings(settings);
        reverb.reset();
        // Noise until 32 s: a frozen network must ignore it. Thawed at 33 s, the tail must decay.
        Stereo input = noise(36 * second, 5, 0.5f);
        std::fill(input.left.begin() + 32 * second, input.left.end(), 0.0f);
        std::fill(input.right.begin() + 32 * second, input.right.end(), 0.0f);
        Settings frozen = settings;
        frozen.freeze = true;
        const std::array<Change, 2> changes{{{3 * second / 2, frozen}, {33 * second, settings}}};
        const std::uint32_t plan[] = {512};
        const Stereo output = render(reverb, input, plan, changes);
        const auto energy = [&output](std::size_t start, std::size_t end) {
            return meanSquare(output.left, start, end) + meanSquare(output.right, start, end);
        };
        const double reference = energy(2 * second, 3 * second);
        double lowest = 0.0;
        double highest = 0.0;
        for (std::size_t window = 2; window < 32; ++window) {
            const double level = 10.0 * std::log10(energy(window * second, (window + 1) * second) / reference);
            lowest = std::min(lowest, level);
            highest = std::max(highest, level);
        }
        const double thawed = 10.0 * std::log10(energy(35 * second, 36 * second) / energy(32 * second, 33 * second));
        std::printf("fdn freeze, %u lines: 1 s windows from 2 s to 32 s within %+.4f / %+.4f dB of the first; "
                    "2 s after thawing %.1f dB\n",
                    lines, lowest, highest, thawed);
        KEEL_CHECK(allFinite(output));
        KEEL_CHECK(reference > 1.0e-4);
        KEEL_CHECK(lowest >= -0.5 && highest <= 0.5);
        KEEL_CHECK(thawed < -30.0);
    }
}

// Stability while the decay and the damping move rests on this measurement, not on a bound: the
// shelf of one line, taken alone, is not contractive while the 80 ms smoothing carries a decay
// from 60 s to 0.1 s (its time-varying gain is above 1; docs/ALGORITHMIC_REVERB.md section 3.3).
// The network's stored energy is watched instead, through abrupt and repeated extreme changes.
KEEL_TEST(dsp_fdn_reverb_stored_energy_does_not_grow_while_decay_and_damping_jump) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    const Reverb unprepared;
    KEEL_CHECK_EQ(unprepared.storedEnergy(), 0.0);
    struct Tone {
        float decay;
        float ratio;
        float damping;
    };
    struct Trajectory {
        const char* name;
        Tone from;
        Tone to;
    };
    const Tone longDark{60.0f, 0.05f, 100.0f};
    const Tone middle{2.0f, 0.5f, 4000.0f};
    const Tone shortDark{0.1f, 0.05f, 100.0f};
    const std::array<Trajectory, 2> trajectories{{
        {"60 s dark <-> 0.1 s dark", longDark, shortDark},
        {"2 s / 0.5 / 4 kHz <-> 0.1 s dark", middle, shortDark},
    }};
    // The energy may rise by at most 1 dB over its lowest value so far: five times the largest rise
    // measured here (0.194 dB, only on the 60 s <-> 0.1 s trajectory with switches 2048 frames apart
    // or more). On the other trajectory the energy only falls (every case reads a rise of 0 dB), so
    // those 24 cases are held by the tail bound alone. The squared shelf state is not an exact storage function of the shelf, so a small
    // rise is not by itself growth. At the end the energy must lie at least 20 dB below where it
    // started; the weakest fall measured is 36.2 dB. Both bounds leave room for a compiler that
    // rounds differently. The fall is slow at ratio 0.05 and 100 Hz because the shelf's group delay
    // at DC stretches the decay of the lowest frequencies (docs/ALGORITHMIC_REVERB.md section 5),
    // which is why the tail bound is not tighter.
    constexpr double kRiseLimitDb = 1.0;
    constexpr double kTailFallDb = 20.0;
    constexpr std::uint32_t block = Reverb::kControlInterval;
    double worstRise = 0.0;
    double weakestFall = std::numeric_limits<double>::infinity();
    for (const double rate : {48000.0, 8000.0}) {
        for (const float size : {0.25f, 1.0f, 2.0f}) {
            for (const std::uint32_t period : {256u, 2048u, 8192u, 24000u}) {
                for (const Trajectory& trajectory : trajectories) {
                    Config config = configFor(rate, 16);
                    config.maxFrames = block;
                    Reverb reverb;
                    KEEL_REQUIRE(reverb.prepare(nrt, config));
                    Settings from;
                    from.size = size;
                    from.modulationDepth = 0.0f;
                    Settings to = from;
                    from.decaySeconds = trajectory.from.decay;
                    from.highDecayRatio = trajectory.from.ratio;
                    from.dampingHz = trajectory.from.damping;
                    to.decaySeconds = trajectory.to.decay;
                    to.highDecayRatio = trajectory.to.ratio;
                    to.dampingHz = trajectory.to.damping;
                    reverb.setSettings(from);
                    reverb.reset();
                    KEEL_CHECK_EQ(reverb.storedEnergy(), 0.0);
                    // 0.5 s of noise (opposite on the two inputs) at the first setting, then 6 s of
                    // silence switching to the other one and back every `period` frames, then 1 s
                    // held at the shortest decay. Measured from 0.1 s after the input stops, once
                    // the diffusers (under 40 ms) have emptied into the lines.
                    const auto second = static_cast<std::uint64_t>(rate);
                    const std::uint64_t inputFrames = second / 2;
                    const std::uint64_t switchingEnd = inputFrames + 6 * second;
                    const std::uint64_t frames = switchingEnd + second;
                    std::uint32_t seed = 12345;
                    std::array<float, block> inLeft{}, inRight{}, outLeft{}, outRight{};
                    double first = 0.0, lowest = 0.0, rise = 0.0, atSwitchingEnd = 0.0, last = 0.0;
                    for (std::uint64_t start = 0; start < frames; start += block) {
                        for (std::uint32_t i = 0; i < block; ++i) {
                            seed = seed * 1664525u + 1013904223u;
                            const float value = static_cast<float>(seed >> 8) / 16777216.0f - 0.5f;
                            inLeft[i] = start + i < inputFrames ? value : 0.0f;
                            inRight[i] = -inLeft[i];
                        }
                        if (start >= switchingEnd) {
                            reverb.setSettings(to);
                        } else if (start >= inputFrames) {
                            reverb.setSettings(((start - inputFrames) / period) % 2 == 0 ? to : from);
                        }
                        reverb.process(inLeft.data(), inRight.data(), outLeft.data(), outRight.data(), block);
                        // Every fourth control tick (the measure reads every line), and at the two ends.
                        const std::uint64_t end = start + block;
                        if (start < inputFrames + second / 10 ||
                            (end % (4 * block) != 0 && end != switchingEnd && end != frames)) {
                            continue;
                        }
                        const double energy = reverb.storedEnergy();
                        KEEL_REQUIRE(std::isfinite(energy));
                        if (first == 0.0) {
                            first = energy;
                            lowest = energy;
                        }
                        if (energy > 0.0 && lowest > 0.0) {
                            rise = std::max(rise, 10.0 * std::log10(energy / lowest));
                        }
                        lowest = std::min(lowest, energy);
                        last = energy;
                        if (end == switchingEnd) {
                            atSwitchingEnd = energy;
                        }
                    }
                    const auto fallDb = [first](double energy) {
                        return energy > 0.0 ? 10.0 * std::log10(first / energy) : std::numeric_limits<double>::infinity();
                    };
                    const double switchingFall = fallDb(atSwitchingEnd);
                    const double tailFall = fallDb(last);
                    std::printf("fdn stored energy, %5.0f Hz, size %.2f, every %5u frames, %-32s: from %.3e, largest "
                                "rise %.4f dB, %.1f dB lower after 6 s of switching, %.1f dB after 1 s at 0.1 s\n",
                                rate, static_cast<double>(size), period, trajectory.name, first, rise, switchingFall,
                                tailFall);
                    KEEL_CHECK(first > 1.0e-3);
                    KEEL_CHECK(rise <= kRiseLimitDb);
                    KEEL_CHECK(tailFall >= kTailFallDb);
                    worstRise = std::max(worstRise, rise);
                    weakestFall = std::min(weakestFall, tailFall);
                }
            }
        }
    }
    std::printf("fdn stored energy: largest rise %.4f dB (bound %.1f), weakest fall by the end %.1f dB (bound %.1f)\n",
                worstRise, kRiseLimitDb, weakestFall, kTailFallDb);
}

KEEL_TEST(dsp_fdn_reverb_output_is_bit_identical_for_every_block_plan_and_after_reset) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double rate = 44100.0;
    Reverb reverb;
    KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, 16)));
    Settings initial;
    initial.decaySeconds = 4.0f;
    initial.modulationDepth = 1.0f;
    initial.modulationHz = 3.0f;
    Settings a = initial;
    a.size = 0.6f;
    a.preDelaySeconds = 0.123f;
    a.decaySeconds = 1.0f;
    a.width = 0.4f;
    a.dampingHz = 1500.0f;
    Settings b = a;
    b.freeze = true;
    Settings c = b;
    c.freeze = false;
    c.size = 1.7f;
    c.diffusion = 0.2f;
    c.modulationDepth = 0.3f;
    c.modulationHz = 0.1f;
    const std::array<Change, 3> changes{{{20011, a}, {60000, b}, {90001, c}}};
    const Stereo input = noise(3 * 44100, 21, 0.5f);
    const std::uint32_t whole[] = {4096};
    reverb.setSettings(initial);
    reverb.reset();
    const Stereo reference = render(reverb, input, whole, changes);
    KEEL_CHECK(allFinite(reference));

    std::vector<std::uint32_t> randomPlan;
    dsp::Pcg32 rng(99, 1);
    for (int i = 0; i < 512; ++i) {
        randomPlan.push_back(rng.next() % 701);
    }
    const std::uint32_t single[] = {1};
    const std::uint32_t ragged[] = {7, 0, 64, 1, 333};
    const std::uint32_t grid[] = {32};
    const std::uint32_t offGrid[] = {31, 33};
    const std::array<std::span<const std::uint32_t>, 5> plans{single, ragged, grid, offGrid, randomPlan};
    for (const std::span<const std::uint32_t> plan : plans) {
        reverb.setSettings(initial);
        reverb.reset();
        KEEL_CHECK(render(reverb, input, plan, changes) == reference);
    }
    for (const Aliasing aliasing : {Aliasing::InPlace, Aliasing::Crossed}) {
        reverb.setSettings(initial);
        reverb.reset();
        KEEL_CHECK(render(reverb, input, ragged, changes, aliasing) == reference);
    }

    // The seed moves the modulation, and nothing else.
    Config otherSeed = configFor(rate, 16);
    otherSeed.seed = 2;
    Reverb seeded;
    KEEL_REQUIRE(seeded.prepare(nrt, otherSeed));
    seeded.setSettings(initial);
    seeded.reset();
    KEEL_CHECK(!(render(seeded, input, whole, changes) == reference));
    Settings still = initial;
    still.modulationDepth = 0.0f;
    seeded.setSettings(still);
    seeded.reset();
    reverb.setSettings(still);
    reverb.reset();
    KEEL_CHECK(render(seeded, input, whole) == render(reverb, input, whole));
}

KEEL_TEST(dsp_fdn_reverb_automation_sweeps_are_finite_and_click_free) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr double rate = 48000.0;
    constexpr std::size_t frames = 3 * 48000;
    constexpr std::uint32_t block = 64;
    // A low tone, so that a click stands out against a smooth signal. It fades in over 100 ms (a sin^2
    // envelope) so that the input has no onset step of its own: the right channel's phase would
    // otherwise start it at 0.42.
    constexpr double tone = 220.0;
    Stereo input(frames);
    for (std::size_t i = 0; i < frames; ++i) {
        const double t = static_cast<double>(i) / rate;
        const double fade = t < 0.1 ? std::sin(0.5 * std::numbers::pi * t / 0.1) : 1.0;
        const double envelope = 0.5 * fade * fade;
        input.left[i] = static_cast<float>(envelope * std::sin(2.0 * std::numbers::pi * tone * t));
        input.right[i] = static_cast<float>(envelope * std::sin(2.0 * std::numbers::pi * tone * t + 1.0));
    }

    struct Sweep {
        const char* name;
        void (*apply)(Settings&, float);
    };
    const Sweep sweeps[] = {
        {"decay", [](Settings& s, float t) { s.decaySeconds = 0.1f * std::pow(600.0f, t); }},
        {"high decay ratio", [](Settings& s, float t) { s.highDecayRatio = 0.05f + 0.95f * t; }},
        {"damping", [](Settings& s, float t) { s.dampingHz = 100.0f * std::pow(200.0f, t); }},
        {"size", [](Settings& s, float t) { s.size = 0.25f + 1.75f * t; }},
        {"pre-delay", [](Settings& s, float t) { s.preDelaySeconds = 0.5f * t; }},
        {"diffusion", [](Settings& s, float t) { s.diffusion = t; }},
        {"modulation depth", [](Settings& s, float t) { s.modulationDepth = t; }},
        {"modulation rate", [](Settings& s, float t) { s.modulationHz = 0.05f * std::pow(100.0f, t); }},
        {"width", [](Settings& s, float t) { s.width = t; }},
        {"freeze", [](Settings& s, float t) { s.freeze = t > 0.5f; }},
        {"everything at once", [](Settings& s, float t) {
             const auto fold = [](float x) { return 1.0f - std::fabs(2.0f * (x - std::floor(x)) - 1.0f); };
             s.decaySeconds = 0.1f * std::pow(600.0f, t);
             s.highDecayRatio = 0.05f + 0.95f * fold(t * 1.3f + 0.2f);
             s.dampingHz = 100.0f * std::pow(200.0f, fold(t * 0.7f + 0.5f));
             s.size = 0.25f + 1.75f * fold(t * 1.9f + 0.1f);
             s.preDelaySeconds = 0.5f * fold(t * 1.1f + 0.7f);
             s.diffusion = fold(t * 2.3f);
             s.modulationDepth = fold(t * 0.9f + 0.3f);
             s.modulationHz = 0.05f * std::pow(100.0f, fold(t * 1.7f + 0.6f));
             s.width = fold(t * 2.9f + 0.4f);
             s.freeze = fold(t * 0.5f + 0.35f) > 0.8f;
         }},
    };
    Stereo firstOutput;
    for (const Sweep& sweep : sweeps) {
        Reverb reverb;
        KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, 16)));
        Settings settings;
        settings.modulationDepth = 0.7f;
        settings.modulationHz = 1.0f;
        reverb.setSettings(settings);
        reverb.reset();
        Stereo output(frames);
        for (std::size_t start = 0; start < frames; start += block) {
            // A triangle from 0 to 1 and back every 1.5 s.
            const double cycle = static_cast<double>(start) / (1.5 * rate);
            const auto t = static_cast<float>(1.0 - std::fabs(2.0 * (cycle - std::floor(cycle)) - 1.0));
            sweep.apply(settings, t);
            reverb.setSettings(settings);
            reverb.process(input.left.data() + start, input.right.data() + start, output.left.data() + start,
                           output.right.data() + start, block);
        }
        const ClickReport left = findClicks(output.left);
        const ClickReport right = findClicks(output.right);
        std::printf("fdn automation, %s: %zu + %zu samples flagged; largest first / second difference over its "
                    "local RMS %.2f / %.2f left, %.2f / %.2f right (threshold %.0f)\n",
                    sweep.name, left.clicks, right.clicks, left.worstFirst, left.worstSecond, right.worstFirst,
                    right.worstSecond, kClickThreshold);
        KEEL_CHECK(allFinite(output));
        KEEL_CHECK_EQ(left.clicks, 0u);
        KEEL_CHECK_EQ(right.clicks, 0u);
        if (firstOutput.frames() == 0) {
            firstOutput = output;
        }
    }
    // The detector is not vacuous. A step s added from frame `at` on changes the second difference by
    // +s at `at` and by -s one frame later, both left out of the reference at `at`; the signal's own
    // second difference there is within the threshold, so the step is flagged whatever the signal does
    // once s > 2 * threshold * reference. Inject 1.1 times that and require it to be the first flag.
    const std::size_t at = frames / 2;
    const double reference = localRms(differenceEnergyPrefix(firstOutput.left, 2), at);
    const auto injectedStep = static_cast<float>(1.1 * (2.0 * kClickThreshold * reference + kClickFloor));
    float local = 0.0f;
    for (std::size_t i = at - kClickRadius; i <= at + kClickRadius; ++i) {
        local = std::max(local, std::fabs(firstOutput.left[i]));
    }
    for (std::size_t i = at; i < frames; ++i) {
        firstOutput.left[i] += injectedStep;
    }
    const ClickReport injected = findClicks(firstOutput.left);
    std::printf("fdn automation: a step of %.2f %% of the local peak added at frame %zu is flagged first at frame %zu\n",
                100.0 * static_cast<double>(injectedStep) / static_cast<double>(local), at, injected.first);
    KEEL_CHECK(injected.clicks >= 1u);
    KEEL_CHECK_EQ(injected.first, at);
}

KEEL_TEST(dsp_fdn_reverb_tail_reaches_exact_silence_without_slowing_down) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    constexpr std::uint32_t block = 512;
    Reverb reverb;
    KEEL_REQUIRE(reverb.prepare(nrt, configFor(48000.0, 16)));
    Settings settings;
    settings.decaySeconds = 0.3f;
    settings.highDecayRatio = 0.05f;
    settings.modulationDepth = 1.0f;
    settings.modulationHz = 2.0f;
    reverb.setSettings(settings);
    reverb.reset();
    const Stereo burst = noise(50 * block, 8, 0.5f);
    std::array<float, block> left{}, right{};
    const std::array<float, block> silence{};
    for (std::uint32_t b = 0; b < 50; ++b) {
        reverb.process(burst.left.data() + b * block, burst.right.data() + b * block, left.data(), right.data(), block);
    }
    constexpr std::size_t blocks = 1000; // 10.7 s of silence
    std::vector<double> nanos(blocks);
    std::size_t lastSound = 0;
    for (std::size_t b = 0; b < blocks; ++b) {
        const auto start = std::chrono::steady_clock::now();
        reverb.process(silence.data(), silence.data(), left.data(), right.data(), block);
        nanos[b] = std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count();
        const auto sounding = [](float x) { return x != 0.0f; };
        if (std::any_of(left.begin(), left.end(), sounding) || std::any_of(right.begin(), right.end(), sounding)) {
            lastSound = b;
        }
    }
    const auto median = [&nanos](std::size_t begin, std::size_t end) {
        std::vector<double> part(nanos.begin() + static_cast<std::ptrdiff_t>(begin),
                                 nanos.begin() + static_cast<std::ptrdiff_t>(end));
        std::sort(part.begin(), part.end());
        return part[part.size() / 2];
    };
    const double early = median(10, 110);
    const double late = median(blocks - 100, blocks);
    std::printf("fdn denormals: last non-zero block %zu of %zu (%.2f s after the input stopped); median block "
                "%.1f us early in the tail, %.1f us in silence\n",
                lastSound, blocks, static_cast<double>((lastSound + 1) * block) / 48000.0, early / 1000.0,
                late / 1000.0);
    KEEL_CHECK(lastSound + 200 < blocks);
    KEEL_CHECK(late <= 3.0 * early);
}

KEEL_TEST(dsp_fdn_reverb_non_finite_input_is_silence_and_huge_input_stays_finite) {
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    Reverb poisoned;
    Reverb clean;
    KEEL_REQUIRE(poisoned.prepare(nrt, configFor(48000.0, 8)));
    KEEL_REQUIRE(clean.prepare(nrt, configFor(48000.0, 8)));
    Stereo input = noise(48000, 4, 0.5f);
    Stereo zeroed = input;
    input.left[100] = std::numeric_limits<float>::quiet_NaN();
    input.right[101] = std::numeric_limits<float>::infinity();
    input.left[20000] = -std::numeric_limits<float>::infinity();
    input.right[30000] = std::numeric_limits<float>::quiet_NaN();
    zeroed.left[100] = 0.0f;
    zeroed.right[101] = 0.0f;
    zeroed.left[20000] = 0.0f;
    zeroed.right[30000] = 0.0f;
    const std::uint32_t plan[] = {256};
    KEEL_CHECK(render(poisoned, input, plan) == render(clean, zeroed, plan));

    Reverb shouted;
    KEEL_REQUIRE(shouted.prepare(nrt, configFor(48000.0, 16)));
    Stereo loud(96000);
    loud.left[0] = 1.0e30f;
    loud.right[5] = -3.0e38f;
    KEEL_CHECK(allFinite(render(shouted, loud, plan)));
}

KEEL_TEST(dsp_fdn_reverb_processing_is_realtime_safe) {
    if (!testing::RealtimeProbe::allocationDetectionAvailable()) {
        KEEL_SKIP("allocation interposition requires Guarded");
    }
    const base::NonRealtime nrt;
    Reverb reverb;
    KEEL_REQUIRE(reverb.prepare(nrt, configFor(48000.0, 16)));
    std::array<float, 512> in{}, left{}, right{};
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] = 0.1f * std::sin(0.05f * static_cast<float>(i));
    }
    Settings a;
    a.modulationDepth = 1.0f;
    Settings b = a;
    b.size = 0.4f;
    b.preDelaySeconds = 0.2f;
    b.freeze = true;
    KEEL_CHECK_REALTIME_SAFE("FdnReverb reset, settings and process", [&]() noexcept {
        realtimeReset(reverb);
        for (int index = 0; index < 64; ++index) {
            realtimeBlock(reverb, (index & 1) != 0 ? b : a, in.data(), left.data(), right.data(), 512);
        }
    });
    KEEL_CHECK(std::isfinite(left[511]) && std::isfinite(right[511]));
}

KEEL_TEST(dsp_fdn_reverb_reports_the_bytes_prepare_requested) {
    // High Wired Nerves' cost model estimated what the object could report (their D-050). It now
    // reports it, and the number is checked against the allocator rather than against the same
    // arithmetic written twice: prepare() makes exactly two aligned requests, the rings and the
    // prime table, and memoryBytes() is their sum.
    const base::NonRealtime nrt;
    Reverb reverb;
    KEEL_CHECK_EQ(reverb.memoryBytes(), std::size_t{0});

    const std::uint64_t countBefore = base::alignedAllocationCount();
    const std::uint64_t bytesBefore = base::alignedAllocationBytes();
    KEEL_REQUIRE(reverb.prepare(nrt, configFor(48000.0, 8)));
    const std::uint64_t requests = base::alignedAllocationCount() - countBefore;
    const std::uint64_t requested = base::alignedAllocationBytes() - bytesBefore;
    const std::size_t reported = reverb.memoryBytes();
    std::printf("FdnReverb, 8 lines at 48 kHz, size to 2, pre-delay to 0.5 s: %zu bytes reported, %llu requested in %llu allocation(s)\n",
                reported, static_cast<unsigned long long>(requested), static_cast<unsigned long long>(requests));
    KEEL_CHECK_EQ(requests, std::uint64_t{2});
    KEEL_CHECK_EQ(static_cast<std::uint64_t>(reported), requested);

    // Fixed while processing and across reset: the rings are the memory, and they are allocated once.
    std::array<float, 512> in{}, left{}, right{};
    for (std::size_t i = 0; i < in.size(); ++i) {
        in[i] = 0.1f * std::sin(0.05f * static_cast<float>(i));
    }
    for (int block = 0; block < 16; ++block) {
        reverb.process(in.data(), in.data(), left.data(), right.data(), 512);
    }
    reverb.reset();
    KEEL_CHECK_EQ(reverb.memoryBytes(), reported);
    KEEL_CHECK_EQ(base::alignedAllocationCount() - countBefore, std::uint64_t{2});

    // A refused configuration leaves the number as it was, with the preparation it describes.
    Config bad = configFor(48000.0, 8);
    bad.lineCount = 12;
    KEEL_CHECK(!reverb.prepare(nrt, bad));
    KEEL_CHECK_EQ(reverb.memoryBytes(), reported);

    // It follows the configuration: more lines, a larger size and a longer pre-delay all cost.
    Reverb bigger;
    Config large = configFor(48000.0, 16);
    large.maxSize = 2.0;
    large.maxPreDelaySeconds = 2.0;
    KEEL_REQUIRE(bigger.prepare(nrt, large));
    Reverb smaller;
    Config small = configFor(48000.0, 8);
    small.maxSize = 0.25;
    small.maxPreDelaySeconds = 0.0;
    KEEL_REQUIRE(smaller.prepare(nrt, small));
    std::printf("FdnReverb memory: %zu bytes at 8 lines, size 0.25, no pre-delay; %zu at 16 lines, size 2, 2 s pre-delay\n",
                smaller.memoryBytes(), bigger.memoryBytes());
    KEEL_CHECK(smaller.memoryBytes() < reported);
    KEEL_CHECK(reported < bigger.memoryBytes());
}

KEEL_TEST(dsp_fdn_reverb_modulation_ramps_per_sample_without_a_staircase) {
    // The DSP library's mutation run OR-009 (2026-10-06, property P4): the modulated lines' allpass
    // coefficients move along their sines at the control ticks and ramp per sample in between. Held for 31
    // frames and caught up on the 32nd they passed every suite. Their effect on the output is too small to
    // find it there: such a staircase raised the sidebands of a 1 kHz tone at 1 kHz +/- k fs / 32 from 146 to
    // 136 dB under the tone, measured 2026-10-06 - so the coefficients are read where they are, frame by
    // frame, through modulationCoefficient(). Its steps are a few ulps each, so rounding is most of what
    // makes them unequal: each frame adds the interval's step and rounds (half an ulp), and a tick restarts
    // from the exact end value, which takes up the interval's accumulated rounding (at most 32 halves) in
    // its first step. So, with the modulation at its fastest and deepest, no step of an interval that moves a
    // coefficient by more than 64 ulps may exceed the interval's mean step by more than 20 ulps - ulps of the
    // largest magnitude in it and the interval before, whose rounding its first step carries: the coefficient
    // crosses binades and passes near zero, so one value's ulp can be far smaller than the ones the sum
    // rounded at (measured 2026-10-06: 23 such ulps, from a previous interval one binade up). A staircase puts
    // the interval's whole movement into one step. At least half the intervals must move that much.
    const base::NonRealtime nrt;
    const rt::DenormalGuard denormals;
    std::uint32_t failures = 0;
    for (const double rate : {44100.0, 48000.0, 96000.0}) {
        for (const std::uint32_t lines : {8u, 16u}) {
            Reverb reverb;
            KEEL_REQUIRE(reverb.prepare(nrt, configFor(rate, lines)));
            Settings settings;
            settings.modulationDepth = 1.0f;
            settings.modulationHz = Reverb::kMaxModulationHz;
            reverb.setSettings(settings);
            reverb.reset();
            const std::uint32_t modulated = lines / 2;
            const auto frames = static_cast<std::uint32_t>(rate / 2.0);
            std::vector<std::vector<float>> coefficient(modulated, std::vector<float>(frames, 0.0f));
            const float silence = 0.0f;
            float left = 0.0f;
            float right = 0.0f;
            for (std::uint32_t n = 0; n < frames; ++n) {
                reverb.process(&silence, &silence, &left, &right, 1);
                for (std::uint32_t m = 0; m < modulated; ++m) {
                    coefficient[m][n] = reverb.modulationCoefficient(m);
                }
            }
            double worstExcess = -1.0e9; // ulps by which an interval's largest step exceeds its mean
            double largestMove = 0.0;    // ulps, the most an interval moved a coefficient
            std::uint32_t checked = 0;
            std::uint32_t intervals = 0;
            const std::uint32_t interval = Reverb::kControlInterval;
            for (std::uint32_t m = 0; m < modulated; ++m) {
                for (std::uint32_t start = interval; start + interval <= frames; start += interval) {
                    double largest = 0.0;
                    double sum = 0.0;
                    for (std::uint32_t n = start; n < start + interval; ++n) {
                        const double move = std::fabs(static_cast<double>(coefficient[m][n]) - static_cast<double>(coefficient[m][n - 1]));
                        largest = std::max(largest, move);
                        sum += move;
                    }
                    // The first step carries the previous interval's rounding, made at its magnitudes.
                    float widest = 0.0f;
                    for (std::uint32_t n = start - interval; n < start + interval; ++n) {
                        widest = std::max(widest, std::fabs(coefficient[m][n]));
                    }
                    ++intervals;
                    const double ulp = static_cast<double>(std::nextafter(widest, 2.0f) - widest);
                    largestMove = std::max(largestMove, sum / ulp);
                    if (sum > 64.0 * ulp) {
                        ++checked;
                        worstExcess = std::max(worstExcess, (largest - sum / interval) / ulp);
                    }
                }
            }
            const bool ok = worstExcess <= 20.0 && 2 * checked >= intervals;
            failures += ok ? 0u : 1u;
            std::printf("    %5.0f Hz, %2u lines: %u of %u intervals move a coefficient by more than 64 ulps (at most %.0f); "
                        "there the largest step exceeds the mean by at most %.1f ulps%s\n",
                        rate, lines, checked, intervals, largestMove, worstExcess, ok ? "" : "  <- FAILS");
        }
    }
    KEEL_CHECK_EQ(failures, 0u);
}
