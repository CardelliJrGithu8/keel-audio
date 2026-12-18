// The spectral engine: windows, the frame ring's timing, exact reconstruction through the STFT
// under every block partition, the window pairs the STFT refuses and the inert engine a refusal
// leaves, two channels under every block partition and the handler state that breaks it, the
// phase vocoder on stable tones (plain, frozen, shifted, scaled), the operators, sinusoidal
// resynthesis and realtime safety.

#include <keel/base/assert.hpp>
#include <keel/dsp/fft.hpp>
#include <keel/spectral/frame_ring.hpp>
#include <keel/spectral/operators.hpp>
#include <keel/spectral/phase_vocoder.hpp>
#include <keel/spectral/resynth.hpp>
#include <keel/spectral/stft.hpp>
#include <keel/spectral/window.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <memory>
#include <numbers>
#include <span>
#include <string_view>
#include <vector>

using namespace keel;
using keel::base::NonRealtime;
using keel::dsp::Complex;

namespace {

std::vector<float> pseudoRandom(std::size_t n, uint32_t seed) {
    std::vector<float> data(n);
    uint32_t state = seed;
    for (float& v : data) {
        state = state * 1664525u + 1013904223u;
        v = static_cast<float>(state >> 8) / 16777216.0f - 0.5f;
    }
    return data;
}

std::vector<float> sine(std::size_t n, double frequencyBins, uint32_t fftSize, float amplitude) {
    std::vector<float> data(n);
    for (std::size_t i = 0; i < n; ++i) {
        data[i] = amplitude * static_cast<float>(std::sin(2.0 * std::numbers::pi * frequencyBins * static_cast<double>(i) / fftSize));
    }
    return data;
}

struct Tone {
    float frequencyBins = 0.0f;
    float amplitude = 0.0f;
};

/// The strongest sinusoid in `signal[start, start + fftSize)`: Hann analysis, parabolic peak.
Tone measureTone(const std::vector<float>& signal, std::size_t start, uint32_t fftSize) {
    const NonRealtime nrt;
    std::vector<float> window(fftSize);
    spectral::fillWindow(spectral::WindowShape::Hann, window);
    std::vector<float> frame(fftSize);
    double sum = 0.0;
    for (uint32_t i = 0; i < fftSize; ++i) {
        frame[i] = signal[start + i] * window[i];
        sum += static_cast<double>(window[i]);
    }
    dsp::RealFft fft(nrt, fftSize);
    std::vector<Complex> bins(fft.bins());
    fft.forward(frame, bins);
    spectral::Peak peaks[1];
    const uint32_t found = spectral::pickPeaks(bins, 0.0f, peaks);
    if (found == 0) {
        return {};
    }
    return Tone{peaks[0].frequency, 2.0f * peaks[0].magnitude / static_cast<float>(sum)};
}

float rms(const std::vector<float>& signal, std::size_t start, std::size_t count) {
    double energy = 0.0;
    for (std::size_t i = start; i < start + count; ++i) {
        energy += static_cast<double>(signal[i]) * static_cast<double>(signal[i]);
    }
    return static_cast<float>(std::sqrt(energy / static_cast<double>(count)));
}

/// Runs a signal through an Stft in blocks from `blockSizes` (cycling), one channel.
std::vector<float> runStft(spectral::Stft& stft, const std::vector<float>& input, const std::vector<uint32_t>& blockSizes,
                           spectral::FrameHandler handler) {
    std::vector<float> output(input.size(), 0.0f);
    std::size_t position = 0;
    std::size_t cycle = 0;
    while (position < input.size()) {
        const uint32_t frames = static_cast<uint32_t>(std::min<std::size_t>(blockSizes[cycle % blockSizes.size()], input.size() - position));
        const float* in = input.data() + position;
        float* out = output.data() + position;
        stft.process(&in, &out, frames, handler);
        position += frames;
        ++cycle;
    }
    return output;
}

/// A handler that runs the phase vocoder, optionally freezing, shifting or scaling.
struct VocoderRig {
    spectral::PhaseVocoder vocoder;
    std::vector<float> magnitude;
    std::vector<float> frequency;
    std::vector<float> heldMagnitude;
    std::vector<float> heldFrequency;
    std::vector<float> heldPhase;
    std::vector<float> outMagnitude;
    std::vector<float> outFrequency;
    std::vector<float> outPhase;
    uint32_t frames = 0;
    uint32_t freezeAtFrame = 0; // 0: never
    float shiftBins = 0.0f;
    float scaleRatio = 1.0f;
    bool frozen = false;
    uint32_t shiftAfterFrame = 0;      // frames rendered unshifted before the shift begins
    bool carryPhase = false;           // relocations write the `from` map and synthesise reads it
    std::unique_ptr<bool[]> lockFlags; // the per-bin lock mask passed to synthesise; null: none
    std::vector<std::uint32_t> from;   // the relocation maps, when carryPhase
    std::vector<std::uint32_t> to;

    /// Gives the rig a lock mask with every bin set to `value`; edit bins in lockFlags afterwards.
    void maskEveryBin(bool value) {
        lockFlags = std::make_unique<bool[]>(vocoder.bins());
        std::fill_n(lockFlags.get(), vocoder.bins(), value);
    }
    [[nodiscard]] std::span<const bool> lock() const noexcept {
        return lockFlags ? std::span<const bool>(lockFlags.get(), vocoder.bins()) : std::span<const bool>{};
    }
    [[nodiscard]] std::span<std::uint32_t> mapOut() noexcept {
        return carryPhase ? std::span<std::uint32_t>(from) : std::span<std::uint32_t>{};
    }
    [[nodiscard]] std::span<std::uint32_t> targetsOut() noexcept {
        return carryPhase ? std::span<std::uint32_t>(to) : std::span<std::uint32_t>{};
    }
    [[nodiscard]] std::span<const std::uint32_t> map() const noexcept {
        return carryPhase ? std::span<const std::uint32_t>(from) : std::span<const std::uint32_t>{};
    }
    [[nodiscard]] std::span<const std::uint32_t> targets() const noexcept {
        return carryPhase ? std::span<const std::uint32_t>(to) : std::span<const std::uint32_t>{};
    }

    [[nodiscard]] bool configure(const NonRealtime& nrt, uint32_t fftSize, uint32_t hop) {
        if (!vocoder.configure(nrt, fftSize, hop).ok()) {
            return false;
        }
        const uint32_t bins = vocoder.bins();
        magnitude.assign(bins, 0.0f);
        frequency.assign(bins, 0.0f);
        heldMagnitude.assign(bins, 0.0f);
        heldFrequency.assign(bins, 0.0f);
        heldPhase.assign(bins, 0.0f);
        outMagnitude.assign(bins, 0.0f);
        outFrequency.assign(bins, 0.0f);
        outPhase.assign(bins, 0.0f);
        from.assign(bins, 0);
        to.assign(bins, 0);
        return true;
    }

    static void process(void* context, uint32_t, std::span<Complex> bins) noexcept {
        auto* rig = static_cast<VocoderRig*>(context);
        rig->vocoder.analyse(bins, rig->magnitude, rig->frequency);
        ++rig->frames;
        if (rig->freezeAtFrame != 0 && rig->frames == rig->freezeAtFrame) {
            rig->heldMagnitude = rig->magnitude;
            rig->heldFrequency = rig->frequency;
            const std::span<const float> phase = rig->vocoder.analysisPhase();
            for (std::size_t k = 0; k < phase.size(); ++k) {
                rig->heldPhase[k] = phase[k];
            }
            rig->frozen = true;
        }
        const std::vector<float>& mag = rig->frozen ? rig->heldMagnitude : rig->magnitude;
        const std::vector<float>& freq = rig->frozen ? rig->heldFrequency : rig->frequency;
        const std::span<const float> phase = rig->frozen ? std::span<const float>(rig->heldPhase) : rig->vocoder.analysisPhase();
        if (rig->shiftBins != 0.0f && rig->frames > rig->shiftAfterFrame) {
            spectral::shiftSpectrum(mag, freq, phase, rig->shiftBins, rig->outMagnitude, rig->outFrequency, rig->outPhase,
                                    rig->mapOut(), rig->targetsOut());
            rig->vocoder.synthesise(rig->outMagnitude, rig->outFrequency, bins, rig->outPhase, rig->lock(), rig->map(),
                                    rig->targets(), mag);
        } else if (rig->scaleRatio != 1.0f) {
            spectral::scaleSpectrum(mag, freq, phase, rig->scaleRatio, rig->outMagnitude, rig->outFrequency, rig->outPhase,
                                    rig->mapOut(), rig->targetsOut());
            rig->vocoder.synthesise(rig->outMagnitude, rig->outFrequency, bins, rig->outPhase, rig->lock(), rig->map(),
                                    rig->targets(), mag);
        } else if (rig->frozen) {
            rig->vocoder.synthesise(mag, freq, bins, rig->heldPhase, rig->lock());
        } else {
            rig->vocoder.synthesise(mag, freq, bins, {}, rig->lock());
        }
    }

    spectral::FrameHandler handler() noexcept { return spectral::FrameHandler{&VocoderRig::process, this}; }
};

} // namespace

KEEL_TEST(spectral_windows_have_the_expected_sums) {
    std::vector<float> window(1024);
    spectral::fillWindow(spectral::WindowShape::Hann, window);
    double sum = 0.0;
    for (const float w : window) {
        sum += static_cast<double>(w);
    }
    KEEL_CHECK_NEAR(sum, 512.0, 1e-3);
    KEEL_CHECK_NEAR(window[0], 0.0f, 1e-7f);
    KEEL_CHECK_NEAR(window[512], 1.0f, 1e-7f);
    spectral::fillWindow(spectral::WindowShape::Sine, window);
    double squares = 0.0;
    for (const float w : window) {
        squares += static_cast<double>(w) * static_cast<double>(w);
    }
    KEEL_CHECK_NEAR(squares, 512.0, 1e-3);
    spectral::fillWindow(spectral::WindowShape::Rectangular, window);
    KEEL_CHECK_EQ(window[7], 1.0f);
    KEEL_CHECK(std::string_view(spectral::windowShapeName(spectral::WindowShape::BlackmanHarris)) == "blackman-harris");
}

KEEL_TEST(spectral_frame_ring_releases_samples_with_a_fixed_latency) {
    const NonRealtime nrt;
    spectral::FrameRing ring;
    KEEL_REQUIRE(ring.configure(nrt, 16, 4).ok());
    KEEL_CHECK_EQ(ring.latency(), 15u);
    KEEL_CHECK(!ring.configure(nrt, 12, 4).ok()); // not a power of two
    KEEL_CHECK(!ring.configure(nrt, 16, 3).ok()); // hop does not divide
    KEEL_REQUIRE(ring.configure(nrt, 16, 4).ok());
    std::vector<float> input(200);
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<float>(i + 1);
    }
    std::vector<float> output;
    std::vector<float> frame(16);
    std::size_t position = 0;
    while (position < input.size()) {
        const uint32_t count = static_cast<uint32_t>(std::min<std::size_t>(3, input.size() - position));
        uint32_t consumed = 0;
        while (consumed < count) {
            consumed += ring.push(input.data() + position + consumed, count - consumed);
            float pulled[8];
            uint32_t n = ring.pull(pulled, 8);
            output.insert(output.end(), pulled, pulled + n);
            if (ring.frameDue()) {
                ring.readFrame(frame.data());
                for (float& v : frame) {
                    v *= 0.25f; // every sample sits in 16 / 4 frames
                }
                ring.writeFrame(frame.data());
                n = ring.pull(pulled, 8);
                output.insert(output.end(), pulled, pulled + n);
            }
        }
        KEEL_CHECK_EQ(output.size(), position + count); // one output per input at every block end
        position += count;
    }
    // Output n is input n - 15; the first 15 are zero.
    for (std::size_t n = 0; n < 15; ++n) {
        KEEL_CHECK_EQ(output[n], 0.0f);
    }
    float worst = 0.0f;
    for (std::size_t n = 15; n < output.size(); ++n) {
        worst = std::fmax(worst, std::fabs(output[n] - input[n - 15]));
    }
    KEEL_CHECK(worst < 1e-4f);
}

KEEL_TEST(spectral_stft_reconstructs_the_input_with_a_delay) {
    const NonRealtime nrt;
    struct Case {
        uint32_t fftSize;
        uint32_t hop;
        spectral::WindowShape analysis;
        spectral::WindowShape synthesis;
    };
    const Case cases[] = {
        {1024, 256, spectral::WindowShape::Hann, spectral::WindowShape::Hann},
        {512, 128, spectral::WindowShape::Sine, spectral::WindowShape::Sine},
        {256, 64, spectral::WindowShape::Blackman, spectral::WindowShape::Hann},
        {1024, 512, spectral::WindowShape::Hann, spectral::WindowShape::Rectangular},
        {64, 64, spectral::WindowShape::Rectangular, spectral::WindowShape::Rectangular},
        // Blackman-Harris into itself at half overlap: the accepted pair whose synthesis gain comes
        // nearest the bound (stft.cpp), so the one where rounding is amplified most.
        {1024, 512, spectral::WindowShape::BlackmanHarris, spectral::WindowShape::BlackmanHarris},
    };
    for (const Case& c : cases) {
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = c.fftSize;
        config.hop = c.hop;
        config.analysisWindow = c.analysis;
        config.synthesisWindow = c.synthesis;
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        KEEL_CHECK_EQ(stft.latency(), c.fftSize - 1);
        const std::vector<float> input = pseudoRandom(8192, c.fftSize);
        const std::vector<float> output = runStft(stft, input, {480}, spectral::FrameHandler{});
        float worst = 0.0f;
        for (std::size_t n = c.fftSize; n < output.size(); ++n) {
            worst = std::fmax(worst, std::fabs(output[n] - input[n - (c.fftSize - 1)]));
        }
        std::printf("stft identity, %s into %s, %u/%u: worst |output - input| %.3e on noise in [-0.5, 0.5)\n",
                    spectral::windowShapeName(c.analysis), spectral::windowShapeName(c.synthesis), c.fftSize,
                    c.hop, static_cast<double>(worst));
        // The clean worst is the printed figure above, 2.980e-07 for Blackman-Harris into itself and
        // 1.788e-07 or less for the rest, on the MSVC and clang-cl Guarded builds alike; 2e-6 leaves a
        // margin of more than 6 over the worst. The bound was 2e-5, which passed an error of 1e-5 on
        // every bin put into the transform on purpose - an engine with that defect is not exact.
        KEEL_CHECK(worst < 2e-6f);
        for (std::size_t n = 0; n + 1 < c.fftSize; ++n) {
            KEEL_CHECK_EQ(output[n], 0.0f);
        }
    }
}

KEEL_TEST(spectral_stft_output_is_identical_under_every_block_partition) {
    const NonRealtime nrt;
    const std::vector<float> input = pseudoRandom(6000, 99);
    VocoderRig rig;
    KEEL_REQUIRE(rig.configure(nrt, 512, 128));
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = 512;
    config.hop = 128;
    KEEL_REQUIRE(stft.configure(nrt, config).ok());
    const std::vector<float> reference = runStft(stft, input, {512}, rig.handler());
    const std::vector<std::vector<uint32_t>> plans = {{1}, {7}, {64}, {1000}, {3, 129, 511, 2}};
    for (const std::vector<uint32_t>& plan : plans) {
        stft.reset();
        rig.vocoder.reset();
        const std::vector<float> output = runStft(stft, input, plan, rig.handler());
        std::size_t differences = 0;
        for (std::size_t n = 0; n < output.size(); ++n) {
            differences += output[n] != reference[n] ? 1u : 0u;
        }
        KEEL_CHECK_EQ(differences, std::size_t{0});
    }
}

namespace {

/// What configure judges a window pair by, recomputed here from the windows themselves: the smallest
/// overlap-add sum over the frame positions, and the largest synthesis gain where that sum is positive.
struct Overlap {
    double smallestSum = 0.0;
    double largestGain = 0.0;
};

Overlap overlapOf(uint32_t fftSize, uint32_t hop, spectral::WindowShape analysis,
                  spectral::WindowShape synthesis) {
    std::vector<float> a(fftSize);
    std::vector<float> s(fftSize);
    spectral::fillWindow(analysis, a);
    spectral::fillWindow(synthesis, s);
    std::vector<double> sum(hop, 0.0);
    for (uint32_t i = 0; i < fftSize; ++i) {
        sum[i % hop] += static_cast<double>(a[i]) * static_cast<double>(s[i]);
    }
    Overlap overlap;
    overlap.smallestSum = *std::min_element(sum.begin(), sum.end());
    for (uint32_t j = 0; j < fftSize; ++j) {
        if (sum[j % hop] > 0.0) {
            overlap.largestGain =
                std::max(overlap.largestGain, std::fabs(static_cast<double>(s[j])) / sum[j % hop]);
        }
    }
    return overlap;
}

spectral::StftConfig stftConfig(uint32_t fftSize, uint32_t hop, spectral::WindowShape analysis,
                                spectral::WindowShape synthesis) {
    spectral::StftConfig config;
    config.fftSize = fftSize;
    config.hop = hop;
    config.analysisWindow = analysis;
    config.synthesisWindow = synthesis;
    return config;
}

bool refusedFor(const base::Status& status, std::string_view reason) {
    return !status.ok() && std::string_view(status.error().message).find(reason) != std::string_view::npos;
}

std::atomic<int> gPreconditions{0};

void countPrecondition(const char* /*kind*/, const char* /*expression*/, const char* /*file*/,
                       int /*line*/) noexcept KEEL_RT {
    gPreconditions.fetch_add(1, std::memory_order_relaxed);
}

/// Counts failed contract checks instead of aborting, for the length of a scope.
struct PreconditionCounter {
    PreconditionCounter() noexcept {
        gPreconditions.store(0);
        base::setAssertHandler(&countPrecondition);
    }
    ~PreconditionCounter() noexcept { base::setAssertHandler(nullptr); }
    [[nodiscard]] int count() const noexcept { return gPreconditions.load(); }
};

} // namespace

KEEL_TEST(spectral_stft_refuses_a_window_pair_by_either_limit_alone) {
    // At hop == fftSize every frame position is carried by one frame, so the overlap-add sum there is
    // analysis * synthesis at that position alone. Rectangular into Hann has a zero sum at position 0,
    // Hann's zero, and a gain of 1 everywhere else: only the floor refuses it. Hamming into Hamming has
    // no zero but a gain of one over Hamming's smallest value: only the bound refuses it. So deleting
    // either limit fails one of these, which a pair that trips both (Hann into Hann) could not show.
    // Blackman-Harris into itself at half overlap is the pair whose gain comes nearest the bound among
    // those accepted, and it stays accepted.
    const NonRealtime nrt;
    using spectral::WindowShape;
    const Overlap floorOnly = overlapOf(1024, 1024, WindowShape::Rectangular, WindowShape::Hann);
    const Overlap boundOnly = overlapOf(1024, 1024, WindowShape::Hamming, WindowShape::Hamming);
    const Overlap nearest = overlapOf(1024, 512, WindowShape::BlackmanHarris, WindowShape::BlackmanHarris);
    std::printf("stft window pairs: rectangular into hann 1024/1024 smallest sum %.3e, largest gain %.4f; "
                "hamming into hamming 1024/1024 smallest sum %.4f, largest gain %.4f; "
                "blackman-harris into blackman-harris 1024/512 smallest sum %.4f, largest gain %.4f\n",
                floorOnly.smallestSum, floorOnly.largestGain, boundOnly.smallestSum, boundOnly.largestGain,
                nearest.smallestSum, nearest.largestGain);
    // The fixtures are what they claim to be: each trips one limit and not the other.
    KEEL_CHECK(floorOnly.smallestSum <= 1e-12 && floorOnly.largestGain <= 4.0);
    KEEL_CHECK(boundOnly.smallestSum > 1e-12 && boundOnly.largestGain > 4.0);
    KEEL_CHECK(nearest.smallestSum > 1e-12 && nearest.largestGain <= 4.0);

    spectral::Stft stft;
    KEEL_CHECK(
        refusedFor(stft.configure(nrt, stftConfig(1024, 1024, WindowShape::Rectangular, WindowShape::Hann)),
                   "no frame carries"));
    KEEL_CHECK(
        refusedFor(stft.configure(nrt, stftConfig(1024, 1024, WindowShape::Hamming, WindowShape::Hamming)),
                   "synthesis gain exceeds"));
    KEEL_CHECK(
        stft.configure(nrt, stftConfig(1024, 512, WindowShape::BlackmanHarris, WindowShape::BlackmanHarris))
            .ok());
    KEEL_CHECK(
        stft.configure(nrt, stftConfig(64, 64, WindowShape::Rectangular, WindowShape::Rectangular)).ok());
}

KEEL_TEST(spectral_stft_window_rule_accepts_every_hop_up_to_half_the_frame) {
    // Every power-of-two frame from 4 to 16384, every hop that divides it and all 36 pairs of Keel's
    // windows. configure accepts every configuration whose hop is at most half the frame, and at hop ==
    // fftSize exactly rectangular analysis into a synthesis window that never reaches zero - what
    // stft.hpp and docs/SPECTRAL.md §2 say. The two gains printed are the edges of the gap the bound
    // of 4 sits in (stft.cpp): the largest any accepted configuration reaches, and the smallest of a
    // configuration refused by the bound alone.
    const NonRealtime nrt;
    using spectral::WindowShape;
    std::size_t configurations = 0;
    std::size_t refusedUpToHalf = 0;
    std::size_t wrongAtFullHop = 0;
    double worstAccepted = 0.0;
    double nearestRefused = std::numeric_limits<double>::infinity();
    spectral::StftConfig worstAcceptedAt;
    spectral::StftConfig nearestRefusedAt;
    for (uint32_t n = 4; n <= 16384; n *= 2) {
        for (uint32_t hop = 1; hop <= n; hop *= 2) {
            for (uint32_t a = 0; a < spectral::kWindowShapeCount; ++a) {
                for (uint32_t s = 0; s < spectral::kWindowShapeCount; ++s) {
                    const spectral::StftConfig config =
                        stftConfig(n, hop, static_cast<WindowShape>(a), static_cast<WindowShape>(s));
                    spectral::Stft stft;
                    const bool accepted = stft.configure(nrt, config).ok();
                    const Overlap overlap = overlapOf(n, hop, config.analysisWindow, config.synthesisWindow);
                    ++configurations;
                    if (hop <= n / 2) {
                        refusedUpToHalf += accepted ? 0 : 1;
                    } else {
                        const bool noZero = config.synthesisWindow == WindowShape::Rectangular ||
                                            config.synthesisWindow == WindowShape::Hamming ||
                                            config.synthesisWindow == WindowShape::BlackmanHarris;
                        const bool expected = config.analysisWindow == WindowShape::Rectangular && noZero;
                        wrongAtFullHop += accepted == expected ? 0 : 1;
                    }
                    if (accepted && overlap.largestGain > worstAccepted) {
                        worstAccepted = overlap.largestGain;
                        worstAcceptedAt = config;
                    }
                    if (!accepted && overlap.smallestSum > 1e-12 && overlap.largestGain < nearestRefused) {
                        nearestRefused = overlap.largestGain;
                        nearestRefusedAt = config;
                    }
                }
            }
        }
    }
    std::printf("stft window rule: %zu configurations; refused with hop <= fftSize / 2: %zu; "
                "wrong at hop == fftSize: %zu\n",
                configurations, refusedUpToHalf, wrongAtFullHop);
    std::printf("stft window rule: largest gain accepted %.4f (%s into %s, %u/%u); "
                "smallest gain refused by the bound %.4f (%s into %s, %u/%u)\n",
                worstAccepted, spectral::windowShapeName(worstAcceptedAt.analysisWindow),
                spectral::windowShapeName(worstAcceptedAt.synthesisWindow), worstAcceptedAt.fftSize,
                worstAcceptedAt.hop, nearestRefused,
                spectral::windowShapeName(nearestRefusedAt.analysisWindow),
                spectral::windowShapeName(nearestRefusedAt.synthesisWindow), nearestRefusedAt.fftSize,
                nearestRefusedAt.hop);
    KEEL_CHECK_EQ(configurations, std::size_t{4212});
    KEEL_CHECK_EQ(refusedUpToHalf, std::size_t{0});
    KEEL_CHECK_EQ(wrongAtFullHop, std::size_t{0});
    // The bound sits in a wide gap, which is what makes 4 a margin rather than a knife edge.
    KEEL_CHECK(worstAccepted < 3.0);
    KEEL_CHECK(nearestRefused > 12.0);
}

KEEL_TEST(spectral_stft_a_refused_configure_leaves_the_engine_inert) {
    // Whatever refuses a configuration - no channels, the frame geometry, or either limit on the
    // window pair - the engine afterwards has no rings and writes nothing, and its frame count stands.
    // A refusal that kept the previous rings would run on with a configuration the caller was told had
    // failed. process() on an inert engine is a failed precondition in a checked build; the counter
    // turns that from an abort into a number, which says the path taken is the inert one.
    const NonRealtime nrt;
    using spectral::WindowShape;
    spectral::StftConfig noChannels = stftConfig(1024, 256, WindowShape::Hann, WindowShape::Hann);
    noChannels.channels = 0;
    const spectral::StftConfig refusals[] = {
        noChannels,
        stftConfig(1024, 3, WindowShape::Hann, WindowShape::Hann),
        stftConfig(1024, 1024, WindowShape::Rectangular, WindowShape::Hann),
        stftConfig(1024, 1024, WindowShape::Hamming, WindowShape::Hamming),
    };
    const std::vector<float> input = pseudoRandom(4096, 5u);
    for (const spectral::StftConfig& refused : refusals) {
        spectral::Stft stft;
        KEEL_REQUIRE(stft.configure(nrt, stftConfig(1024, 256, WindowShape::Hann, WindowShape::Hann)).ok());
        static_cast<void>(runStft(stft, input, {512}, spectral::FrameHandler{}));
        const std::uint64_t before = stft.framesProcessed();
        KEEL_CHECK(before > 0u);
        KEEL_CHECK(!stft.configure(nrt, refused).ok());
        std::vector<float> output(input.size(), 7.0f);
        const float* in = input.data();
        float* out = output.data();
        int preconditions = 0;
        {
            const PreconditionCounter counter;
            stft.process(&in, &out, static_cast<uint32_t>(input.size()), spectral::FrameHandler{});
            preconditions = counter.count();
        }
        const auto written = std::count_if(output.begin(), output.end(), [](float v) { return v != 7.0f; });
        std::printf("stft refused %u/%u %s into %s, %u channel(s): %lld samples written, "
                    "%llu frames after (%llu before), %d precondition(s)\n",
                    refused.fftSize, refused.hop, spectral::windowShapeName(refused.analysisWindow),
                    spectral::windowShapeName(refused.synthesisWindow), refused.channels,
                    static_cast<long long>(written), static_cast<unsigned long long>(stft.framesProcessed()),
                    static_cast<unsigned long long>(before), preconditions);
        KEEL_CHECK_EQ(written, 0);
        KEEL_CHECK_EQ(stft.framesProcessed(), before);
        KEEL_CHECK_EQ(preconditions, KEEL_CHECKS_ENABLED ? 1 : 0);
        // And nothing of the refused configuration was taken: configure checks the pair before it
        // touches a member, so what the engine reports is still the last configuration it accepted.
        KEEL_CHECK_EQ(stft.config().fftSize, 1024u);
        KEEL_CHECK_EQ(stft.config().hop, 256u);
        KEEL_CHECK(stft.config().analysisWindow == WindowShape::Hann);
        KEEL_CHECK(stft.config().synthesisWindow == WindowShape::Hann);
        KEEL_CHECK(stft.config().channels != 0u);
    }
}

namespace {

using ChannelPair = std::array<std::vector<float>, 2>;

/// Two channels through one Stft, in place, in blocks from `blockSizes` (cycling; a zero entry is a
/// call with no frames).
ChannelPair runStftPair(spectral::Stft& stft, ChannelPair signal, const std::vector<uint32_t>& blockSizes,
                        spectral::FrameHandler handler) {
    const std::size_t length = signal[0].size();
    std::size_t position = 0;
    std::size_t cycle = 0;
    while (position < length) {
        const uint32_t frames = static_cast<uint32_t>(
            std::min<std::size_t>(blockSizes[cycle % blockSizes.size()], length - position));
        const float* in[2] = {signal[0].data() + position, signal[1].data() + position};
        float* out[2] = {signal[0].data() + position, signal[1].data() + position};
        stft.process(in, out, frames, handler);
        position += frames;
        ++cycle;
    }
    return signal;
}

/// Block sizes drawn from [low, high], deterministic: the shape of keel-render's random plan.
std::vector<uint32_t> randomBlocks(uint32_t low, uint32_t high, uint32_t seed, std::size_t count) {
    std::vector<uint32_t> sizes(count);
    uint32_t state = seed;
    for (uint32_t& size : sizes) {
        state = state * 1664525u + 1013904223u;
        size = low + (state >> 8) % (high - low + 1);
    }
    return sizes;
}

/// A vocoder per channel - or, when `shared`, one vocoder for both, whose phase history is then state
/// that every channel writes: the handler the partition condition in stft.hpp excludes.
struct ChannelVocoders {
    std::array<VocoderRig, 2> rigs;
    bool shared = false;

    [[nodiscard]] bool configure(const NonRealtime& nrt, uint32_t fftSize, uint32_t hop) {
        return rigs[0].configure(nrt, fftSize, hop) && rigs[1].configure(nrt, fftSize, hop);
    }
    static void process(void* context, uint32_t channel, std::span<Complex> bins) noexcept {
        auto* self = static_cast<ChannelVocoders*>(context);
        VocoderRig::process(&self->rigs[self->shared ? 0 : channel], channel, bins);
    }
    spectral::FrameHandler handler() noexcept {
        return spectral::FrameHandler{&ChannelVocoders::process, this};
    }
};

struct BlockPlan {
    const char* name;
    std::vector<uint32_t> blocks;
};

/// The counts behind one run of the two-channel partition property.
struct PartitionCounts {
    std::vector<std::size_t> differences; ///< per plan: samples of either channel unlike the first plan's
    std::size_t aloneDifferences = 0;     ///< the first plan against each channel through an Stft of its own
    std::uint64_t frames = 0;             ///< frames the first plan processed (both channels)
    std::size_t samples = 0;              ///< samples compared per plan (both channels)
};

/// The property stft.hpp states: two channels with different inputs through one Stft, with a handler
/// that keeps its state per channel, come out bit for bit the same under every block plan, with the
/// same frame count, and each channel is what it gives run alone. It checks into `ctx`, so a fault
/// injection can run the same check against a silent context.
PartitionCounts checkTwoChannelPartition(keel::testing::Context& ctx, bool shared, uint32_t fftSize,
                                         uint32_t hop, const std::vector<BlockPlan>& plans) {
    const NonRealtime nrt;
    using spectral::WindowShape;
    PartitionCounts counts;
    const ChannelPair input = {pseudoRandom(16 * fftSize, 41u), pseudoRandom(16 * fftSize, 43u)};
    counts.samples = input[0].size() + input[1].size();
    ChannelPair alone;
    for (std::size_t c = 0; c < 2; ++c) {
        VocoderRig rig;
        spectral::Stft stft;
        if (!rig.configure(nrt, fftSize, hop) ||
            !stft.configure(nrt, stftConfig(fftSize, hop, WindowShape::Hann, WindowShape::Hann)).ok()) {
            KEEL_FAIL("two-channel partition: configure refused");
            return counts;
        }
        alone[c] = runStft(stft, input[c], {hop}, rig.handler());
    }
    ChannelPair first;
    for (std::size_t p = 0; p < plans.size(); ++p) {
        ChannelVocoders vocoders;
        vocoders.shared = shared;
        spectral::StftConfig config = stftConfig(fftSize, hop, WindowShape::Hann, WindowShape::Hann);
        config.channels = 2;
        spectral::Stft stft;
        if (!vocoders.configure(nrt, fftSize, hop) || !stft.configure(nrt, config).ok()) {
            KEEL_FAIL("two-channel partition: configure refused");
            return counts;
        }
        const ChannelPair output = runStftPair(stft, input, plans[p].blocks, vocoders.handler());
        if (p == 0) {
            first = output;
            counts.frames = stft.framesProcessed();
        }
        std::size_t partitionDifferences = 0;
        for (std::size_t c = 0; c < 2; ++c) {
            for (std::size_t n = 0; n < output[c].size(); ++n) {
                partitionDifferences += output[c][n] != first[c][n] ? 1u : 0u;
            }
        }
        counts.differences.push_back(partitionDifferences);
        KEEL_CHECK_EQ(partitionDifferences, std::size_t{0});
        KEEL_CHECK_EQ(stft.framesProcessed(), counts.frames);
    }
    std::size_t aloneDifferences = 0;
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t n = 0; n < first[c].size(); ++n) {
            aloneDifferences += first[c][n] != alone[c][n] ? 1u : 0u;
        }
    }
    counts.aloneDifferences = aloneDifferences;
    KEEL_CHECK_EQ(aloneDifferences, std::size_t{0});
    return counts;
}

/// At hop 256: calls that hold one frame of each channel at most ({1}, {256}), up to two ({300}), up to
/// four ({1000}) and sixteen ({4096}), and a mixed plan with zero-length calls in it.
std::vector<BlockPlan> twoChannelPlans() {
    return {{"{1}", {1}},       {"{256}", {256}},   {"{300}", {300}},
            {"{1000}", {1000}}, {"{4096}", {4096}}, {"{0,3,0,129,511,2}", {0, 3, 0, 129, 511, 2}}};
}

void printCounts(const char* what, const std::vector<BlockPlan>& plans, const PartitionCounts& counts) {
    std::printf("%s: samples unlike %s:", what, plans[0].name);
    for (std::size_t p = 1; p < plans.size() && p < counts.differences.size(); ++p) {
        std::printf(" %s %zu,", plans[p].name, counts.differences[p]);
    }
    std::printf(" of %zu; unlike each channel run alone: %zu; frames %llu\n", counts.samples,
                counts.aloneDifferences, static_cast<unsigned long long>(counts.frames));
}

} // namespace

KEEL_TEST(spectral_stft_two_channels_are_identical_under_every_block_partition) {
    // The mono partition test above cannot see how the channels' frames interleave; this one has two
    // channels with different inputs, a vocoder per channel, and plans whose calls hold up to sixteen
    // frames of each channel, zero-length calls among them. Every plan gives the same output bit for
    // bit and the same frame count, and each channel is what it gives run alone - so neither the
    // block plan nor the other channel reaches a channel whose handler keeps its state to itself.
    const std::vector<BlockPlan> plans = twoChannelPlans();
    const PartitionCounts counts = checkTwoChannelPartition(ctx, false, 1024, 256, plans);
    printCounts("stft two channels, 1024/256, a vocoder per channel", plans, counts);
    KEEL_CHECK_EQ(counts.frames, std::uint64_t{2 * 16 * 1024 / 256});
}

KEEL_TEST(spectral_stft_a_vocoder_shared_across_channels_fails_the_partition_property) {
    // The condition stft.hpp puts on the partition guarantee, shown by breaking it: the check above,
    // with one vocoder shared by both channels, run against a silent context. It has to fail, and on
    // what it compares rather than on a configure. Under any order of the channels' frames a shared
    // vocoder is not what each channel gives alone, so that comparison fails whatever order a later
    // engine chooses (lockstep rings, parallel channels); the per-plan counts are printed and not
    // asserted, because which plans differ is exactly the order stft.hpp leaves unspecified. Second,
    // the plans keel-render --validate uses - fixed 512 against random 1 to 512 - at hop 512, where no
    // call it makes holds two frames of a channel, against fixed 1024, where every call does.
    keel::testing::Context probe{keel::testing::Context::kSilent};
    const std::vector<BlockPlan> plans = twoChannelPlans();
    const PartitionCounts counts = checkTwoChannelPartition(probe, true, 1024, 256, plans);
    printCounts("stft two channels, 1024/256, one vocoder shared", plans, counts);
    KEEL_CHECK(probe.failures() > 0);
    KEEL_CHECK(probe.caught().find("aloneDifferences") != std::string::npos);
    KEEL_CHECK(probe.caught().find("configure refused") == std::string::npos);

    keel::testing::Context validator{keel::testing::Context::kSilent};
    const std::vector<BlockPlan> validatorPlans = {
        {"fixed 512", {512}}, {"random 1..512", randomBlocks(1, 512, 7u, 4096)}, {"fixed 1024", {1024}}};
    const PartitionCounts blind = checkTwoChannelPartition(validator, true, 2048, 512, validatorPlans);
    printCounts("stft two channels, 2048/512, one vocoder shared", validatorPlans, blind);
    KEEL_CHECK(validator.caught().find("aloneDifferences") != std::string::npos);
    KEEL_CHECK(validator.caught().find("configure refused") == std::string::npos);
    KEEL_CHECK_EQ(blind.differences.size(), validatorPlans.size());
}

namespace {

/// The one-hop-late pattern (stft.hpp): each channel writes its frame k's energy into slot k mod 2 and
/// scales frame k by a gain from its own and the other channel's frame k - 1, read from slot (k - 1) mod
/// 2 before writing. `oneSlot` is the fault the pattern exists to avoid.
struct OneHopLate {
    std::array<std::array<float, 2>, 2> slot{}; // [channel][k mod 2]
    std::array<std::uint64_t, 2> frames{};      // frames handled per channel
    bool oneSlot = false;

    static void process(void* context, uint32_t channel, std::span<Complex> bins) noexcept {
        auto* self = static_cast<OneHopLate*>(context);
        const std::size_t c = channel & 1u;
        const std::uint64_t k = self->frames[c]++;
        float energy = 0.0f;
        for (const Complex& b : bins) {
            energy += b.re * b.re + b.im * b.im;
        }
        const std::size_t now = self->oneSlot ? 0 : static_cast<std::size_t>(k % 2);
        const std::size_t before = self->oneSlot ? 0 : static_cast<std::size_t>((k + 1) % 2);
        float gain = 1.0f;
        if (k > 0) {
            const float own = self->slot[c][before];
            const float other = self->slot[1 - c][before];
            gain = 1.0f / (1.0f + other / (own + other + 1e-9f)); // between 0.5 and 1, from both channels
        }
        self->slot[c][now] = energy;
        for (Complex& b : bins) {
            b.re *= gain;
            b.im *= gain;
        }
    }
    [[nodiscard]] spectral::FrameHandler handler() noexcept { return spectral::FrameHandler{&OneHopLate::process, this}; }
};

ChannelPair runOneHopLate(const ChannelPair& input, const std::vector<uint32_t>& blocks, bool oneSlot) {
    const NonRealtime nrt;
    spectral::StftConfig config = stftConfig(1024, 256, spectral::WindowShape::Hann, spectral::WindowShape::Hann);
    config.channels = 2;
    spectral::Stft stft;
    if (!stft.configure(nrt, config).ok()) {
        return {};
    }
    OneHopLate state;
    state.oneSlot = oneSlot;
    return runStftPair(stft, input, blocks, state.handler());
}

std::size_t samplesDiffering(const ChannelPair& a, const ChannelPair& b) {
    std::size_t differing = 0;
    for (std::size_t c = 0; c < 2; ++c) {
        for (std::size_t n = 0; n < a[c].size() && n < b[c].size(); ++n) {
            differing += std::memcmp(&a[c][n], &b[c][n], sizeof(float)) != 0 ? 1u : 0u;
        }
    }
    return differing;
}

} // namespace

KEEL_TEST(spectral_stft_the_one_hop_late_pattern_is_the_same_under_every_plan_of_at_most_one_hop) {
    // The Stft's lockstep promise, and what it allows (stft.hpp): with calls of at most one hop, a handler
    // that decides frame k from the other channel's frame k - 1, kept in two slots, gives the same output
    // whatever the block plan, and the same output on both channels for identical inputs. Asked by
    // Velocity Magnet 2026-09-27 (their K-1), whose linked decisions start from this pattern; the backlog
    // had called it NOT VERIFIED. Both of their faults must fail: one slot per channel breaks the
    // symmetry, and calls longer than the hop break the plan independence.
    const ChannelPair input = {pseudoRandom(16 * 1024, 41u), pseudoRandom(16 * 1024, 43u)};
    const std::vector<std::pair<const char*, std::vector<uint32_t>>> plans = {
        {"1", {1}},
        {"37", {37}},
        {"255", {255}},
        {"256", {256}},
        {"mixed with zero-length calls", {0, 100, 0, 256, 3, 0, 153}},
        {"random 1..256", randomBlocks(1, 256, 7u, 4096)},
    };
    const ChannelPair reference = runOneHopLate(input, plans[0].second, false);
    KEEL_REQUIRE(!reference[0].empty());
    for (const auto& plan : plans) {
        const std::size_t differing = samplesDiffering(runOneHopLate(input, plan.second, false), reference);
        std::printf("    plan %s: %zu samples differ from plan 1\n", plan.first, differing);
        KEEL_CHECK_EQ(differing, std::size_t{0});
    }

    // Identical inputs: both channels come out the same, sample for sample.
    const ChannelPair mono = {input[0], input[0]};
    auto channelsDiffering = [](const ChannelPair& pair) {
        std::size_t differing = 0;
        for (std::size_t n = 0; n < pair[0].size(); ++n) {
            differing += std::memcmp(&pair[0][n], &pair[1][n], sizeof(float)) != 0 ? 1u : 0u;
        }
        return differing;
    };
    const std::size_t dualMono = channelsDiffering(runOneHopLate(mono, {256}, false));
    const std::size_t dualMonoOneSlot = channelsDiffering(runOneHopLate(mono, {256}, true));
    const std::size_t longCalls = samplesDiffering(runOneHopLate(input, {1000}, false), reference);
    std::printf("    dual mono: %zu samples differ between the channels with two slots, %zu with one; calls of "
                "1000 frames: %zu samples differ from plan 1\n",
                dualMono, dualMonoOneSlot, longCalls);
    KEEL_CHECK_EQ(dualMono, std::size_t{0});
    KEEL_CHECK(dualMonoOneSlot > 0);
    KEEL_CHECK(longCalls > 0);
}

KEEL_TEST(spectral_stft_and_vocoder_are_realtime_safe) {
    const NonRealtime nrt;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = 1024;
    config.hop = 256;
    config.channels = 2;
    KEEL_REQUIRE(stft.configure(nrt, config).ok());
    ChannelVocoders vocoders; // one per channel, as stft.hpp asks of a handler
    KEEL_REQUIRE(vocoders.configure(nrt, 1024, 256));
    std::vector<float> left = sine(2048, 40.0, 1024, 0.5f);
    std::vector<float> right = left;
    const float* in[2] = {left.data(), right.data()};
    float* out[2] = {left.data(), right.data()};
    const spectral::FrameHandler handler = vocoders.handler();
    KEEL_CHECK_REALTIME_SAFE("stft process with the vocoder", [&]() noexcept { stft.process(in, out, 2048, handler); });
    KEEL_CHECK_EQ(stft.framesProcessed(), std::uint64_t{16});
}

KEEL_TEST(spectral_phase_vocoder_reproduces_a_stable_tone) {
    const NonRealtime nrt;
    for (const bool locking : {true, false}) {
        VocoderRig rig;
        KEEL_REQUIRE(rig.configure(nrt, 1024, 256));
        rig.vocoder.setPhaseLocking(locking);
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        const std::vector<float> input = sine(24000, 100.3, 1024, 0.5f);
        const std::vector<float> output = runStft(stft, input, {256}, rig.handler());
        const Tone tone = measureTone(output, 16000, 1024);
        KEEL_CHECK_NEAR(tone.frequencyBins, 100.3f, 0.1f);
        KEEL_CHECK_NEAR(tone.amplitude, 0.5f, 0.05f);
        KEEL_CHECK_NEAR(rms(output, 16000, 4096), 0.5f / std::numbers::sqrt2_v<float>, 0.03f);
    }
}

KEEL_TEST(spectral_phase_vocoder_recovers_from_input_that_is_not_a_number) {
    // One NaN sample is in every bin of every frame whose window holds it. Until 2026-11-11 the analysis
    // carried it in each bin's lag and the synthesis in each accumulator, and neither is cleared by
    // finite input: the output was NaN from that frame until reset() (found by reading). The frames that
    // hold the sample are silence now, and the tone is back, at its own pitch and level, after them.
    const NonRealtime nrt;
    struct Case {
        const char* name;
        bool locking;
        float shiftBins;
        bool carry;
        float poison;
    };
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float infinity = std::numeric_limits<float>::infinity();
    const Case cases[] = {
        {"locked", true, 0.0f, false, nan},        {"free", false, 0.0f, false, nan},
        {"locked, shifted, carried", true, 7.0f, true, nan}, {"free, shifted", false, 7.0f, false, nan},
        {"locked, an infinity", true, 0.0f, false, infinity}, {"free, shifted, carried, an infinity", false, 7.0f, true, -infinity},
    };
    for (const Case& c : cases) {
        VocoderRig rig;
        KEEL_REQUIRE(rig.configure(nrt, 1024, 256));
        rig.vocoder.setPhaseLocking(c.locking);
        rig.shiftBins = c.shiftBins;
        rig.carryPhase = c.carry;
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        std::vector<float> input = sine(48000, 100.3, 1024, 0.5f);
        input[12000] = c.poison;
        const std::vector<float> output = runStft(stft, input, {256}, rig.handler());
        // The sample has left every window 1024 samples after it went in, and the transform's own delay
        // is a window: from 16000 on, well past both, every sample is a number again.
        std::size_t bad = 0;
        std::size_t lastBad = 0;
        for (std::size_t i = 0; i < output.size(); ++i) {
            if (!std::isfinite(output[i])) {
                bad += i >= 16000 ? 1u : 0u;
                lastBad = i;
            }
        }
        const Tone tone = measureTone(output, 40000, 1024);
        std::printf("  %s: %zu samples not finite after 16000 (last at %zu), tone %.3f bins at %.3f\n", c.name, bad, lastBad,
                    static_cast<double>(tone.frequencyBins), static_cast<double>(tone.amplitude));
        KEEL_CHECK_EQ(bad, std::size_t{0});
        KEEL_CHECK_NEAR(tone.frequencyBins, 100.3f + c.shiftBins, 0.1f);
        KEEL_CHECK_NEAR(tone.amplitude, 0.5f, 0.05f);
        bool phasesFinite = true;
        for (const float phase : rig.vocoder.synthesisPhase()) {
            phasesFinite = phasesFinite && std::isfinite(phase);
        }
        KEEL_CHECK(phasesFinite);
    }

    // The other way in: an operator hands synthesise() a frequency that is not a number. That frame's
    // bin is what the operator made it; the accumulator it reached starts again, so the next frame, with
    // finite values, is finite in every bin.
    for (const bool locking : {true, false}) {
        spectral::PhaseVocoder vocoder;
        KEEL_REQUIRE(vocoder.configure(nrt, 64, 16).ok());
        vocoder.setPhaseLocking(locking);
        const std::uint32_t bins = vocoder.bins();
        std::vector<Complex> frame(bins);
        std::vector<Complex> out(bins);
        std::vector<float> magnitude(bins);
        std::vector<float> frequency(bins);
        auto analyseFrame = [&](int n) {
            for (std::uint32_t k = 0; k < bins; ++k) {
                const double turns = 0.013 * (k + 1) + 0.25 * k * n; // every bin moving at its own centre
                const double level = 1.0 / (1.0 + k);
                frame[k] = Complex{static_cast<float>(level * std::cos(2.0 * std::numbers::pi * turns)),
                                   static_cast<float>(level * std::sin(2.0 * std::numbers::pi * turns))};
            }
            vocoder.analyse(frame, magnitude, frequency);
        };
        analyseFrame(0);
        vocoder.synthesise(magnitude, frequency, out);
        analyseFrame(1);
        std::vector<float> spoiled = frequency;
        spoiled[5] = nan;
        spoiled[9] = infinity;
        vocoder.synthesise(magnitude, spoiled, out);
        analyseFrame(2);
        vocoder.synthesise(magnitude, frequency, out);
        std::size_t bad = 0;
        for (std::uint32_t k = 0; k < bins; ++k) {
            bad += std::isfinite(out[k].re) && std::isfinite(out[k].im) ? 0u : 1u;
            bad += std::isfinite(vocoder.synthesisPhase()[k]) ? 0u : 1u;
        }
        KEEL_CHECK_EQ(bad, std::size_t{0});
    }
}

KEEL_TEST(spectral_freeze_holds_a_tone_after_the_input_stops) {
    const NonRealtime nrt;
    VocoderRig rig;
    KEEL_REQUIRE(rig.configure(nrt, 1024, 256));
    rig.freezeAtFrame = 12;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = 1024;
    config.hop = 256;
    KEEL_REQUIRE(stft.configure(nrt, config).ok());
    std::vector<float> input = sine(30000, 60.7, 1024, 0.4f);
    for (std::size_t i = 16 * 256; i < input.size(); ++i) {
        input[i] = 0.0f; // the input stops at frame 16; the freeze took frame 12
    }
    const std::vector<float> output = runStft(stft, input, {256}, rig.handler());
    const Tone tone = measureTone(output, 24000, 1024);
    KEEL_CHECK_NEAR(tone.frequencyBins, 60.7f, 0.1f);
    KEEL_CHECK_NEAR(tone.amplitude, 0.4f, 0.06f);
    KEEL_CHECK(rms(output, 24000, 4096) > 0.2f);
}

KEEL_TEST(spectral_a_frozen_frame_does_not_hear_the_live_input_fall_silent_and_return) {
    // A bin starts again when what is synthesised there was silent, not when what was analysed was (the
    // header, 2026-09-27). Keyed on the analysis, a frozen frame would start again whenever the live input
    // under it fell silent and came back - a key released and played again, a freeze's commonest moment.
    // So the frozen output must be the same sample for sample whether the live input stays or goes.
    auto runFrozen = [](const std::vector<float>& input) {
        const NonRealtime nrt;
        VocoderRig rig;
        if (!rig.configure(nrt, 1024, 256)) {
            return std::vector<float>{};
        }
        rig.freezeAtFrame = 12;
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        if (!stft.configure(nrt, config).ok()) {
            return std::vector<float>{};
        }
        return runStft(stft, input, {256}, rig.handler());
    };
    const std::vector<float> steady = sine(40000, 60.7, 1024, 0.4f);
    std::vector<float> interrupted = steady;
    for (std::size_t i = 16 * 256; i < 32 * 256; ++i) {
        interrupted[i] = 0.0f; // exactly silent from frame 16 to frame 32, then the tone again
    }
    const std::vector<float> a = runFrozen(steady);
    const std::vector<float> b = runFrozen(interrupted);
    KEEL_REQUIRE(!a.empty());
    KEEL_REQUIRE_EQ(a.size(), b.size());
    std::size_t differing = 0;
    for (std::size_t i = 0; i < a.size(); ++i) {
        differing += std::memcmp(&a[i], &b[i], sizeof(float)) != 0 ? 1u : 0u;
    }
    std::printf("    frozen at frame 12: %zu of %zu samples differ when the live input is silent from frame 16 to "
                "32\n",
                differing, a.size());
    KEEL_CHECK_EQ(differing, std::size_t{0});
}

KEEL_TEST(spectral_shift_and_scale_move_a_tone) {
    const NonRealtime nrt;
    {
        VocoderRig rig;
        KEEL_REQUIRE(rig.configure(nrt, 1024, 256));
        rig.shiftBins = 10.0f;
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        const std::vector<float> output = runStft(stft, sine(24000, 80.4, 1024, 0.5f), {256}, rig.handler());
        const Tone tone = measureTone(output, 16000, 1024);
        KEEL_CHECK_NEAR(tone.frequencyBins, 90.4f, 0.15f);
        KEEL_CHECK_NEAR(tone.amplitude, 0.5f, 0.08f);
    }
    {
        VocoderRig rig;
        KEEL_REQUIRE(rig.configure(nrt, 1024, 256));
        rig.scaleRatio = 1.5f;
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        KEEL_REQUIRE(stft.configure(nrt, config).ok());
        const std::vector<float> output = runStft(stft, sine(24000, 80.4, 1024, 0.5f), {256}, rig.handler());
        const Tone tone = measureTone(output, 16000, 1024);
        KEEL_CHECK_NEAR(tone.frequencyBins, 120.6f, 0.2f);
        KEEL_CHECK_NEAR(tone.amplitude, 0.5f, 0.08f);
    }
}

KEEL_TEST(spectral_operators_mask_and_morph) {
    std::vector<Complex> bins(5, Complex{1.0f, -1.0f});
    const float gain[5] = {1.0f, 0.5f, 0.0f, 2.0f, 1.0f};
    spectral::applyMask(bins, gain);
    KEEL_CHECK_EQ(bins[1].re, 0.5f);
    KEEL_CHECK_EQ(bins[2].im, 0.0f);
    KEEL_CHECK_EQ(bins[3].im, -2.0f);

    const float magA[4] = {1.0f, 0.0f, 2.0f, 4.0f};
    const float freqA[4] = {0.0f, 1.0f, 2.2f, 3.0f};
    const float magB[4] = {0.0f, 3.0f, 2.0f, 0.0f};
    const float freqB[4] = {0.0f, 1.5f, 1.8f, 3.5f};
    float mag[4];
    float freq[4];
    spectral::morphSpectra(magA, freqA, magB, freqB, 0.0f, mag, freq);
    KEEL_CHECK_EQ(mag[3], 4.0f);
    KEEL_CHECK_EQ(freq[2], 2.2f);
    spectral::morphSpectra(magA, freqA, magB, freqB, 1.0f, mag, freq);
    KEEL_CHECK_EQ(mag[1], 3.0f);
    KEEL_CHECK_EQ(freq[1], 1.5f);
    spectral::morphSpectra(magA, freqA, magB, freqB, 0.5f, mag, freq);
    KEEL_CHECK_NEAR(mag[2], 2.0f, 1e-6f);
    KEEL_CHECK_NEAR(freq[2], 2.0f, 1e-6f); // equal weights: the mean
    KEEL_CHECK_NEAR(freq[1], 1.5f, 1e-6f); // silent in a: b's frequency
    KEEL_CHECK_NEAR(freq[3], 3.0f, 1e-6f); // silent in b: a's frequency

    // Scaling by 2 moves the peak at bin 2 to bin 4 and its whole region with it (offset 2), with
    // the frequencies doubled; the lobe shape survives.
    const float magIn[8] = {0.0f, 1.0f, 2.0f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f};
    const float freqIn[8] = {0.0f, 1.1f, 2.2f, 3.3f, 4.0f, 5.0f, 6.0f, 7.0f};
    float magOut[8];
    float freqOut[8];
    spectral::scaleSpectrum(magIn, freqIn, 2.0f, magOut, freqOut);
    KEEL_CHECK_EQ(magOut[3], 1.0f);
    KEEL_CHECK_EQ(magOut[4], 2.0f);
    KEEL_CHECK_EQ(magOut[5], 0.5f);
    KEEL_CHECK_NEAR(freqOut[4], 4.4f, 1e-6f);
    KEEL_CHECK_NEAR(freqOut[5], 6.6f, 1e-6f);
    spectral::scaleSpectrum(magIn, freqIn, 0.5f, magOut, freqOut); // the peak goes to bin 1: offset -1
    KEEL_CHECK_EQ(magOut[0], 1.0f);
    KEEL_CHECK_EQ(magOut[1], 2.0f);
    KEEL_CHECK_EQ(magOut[2], 0.5f);
    KEEL_CHECK_NEAR(freqOut[1], 1.1f, 1e-6f);
    // A shift by 2 bins moves everything; two regions that meet add, the stronger sets the frequency.
    const float magTwo[8] = {0.0f, 0.0f, 2.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    const float freqTwo[8] = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f};
    spectral::shiftSpectrum(magTwo, freqTwo, 2.0f, magOut, freqOut);
    KEEL_CHECK_EQ(magOut[4], 2.0f);
    KEEL_CHECK_EQ(magOut[7], 1.0f);
    KEEL_CHECK_NEAR(freqOut[4], 4.0f, 1e-6f);
    KEEL_CHECK_NEAR(freqOut[7], 7.0f, 1e-6f);
    spectral::scaleSpectrum(magTwo, freqTwo, 0.25f, magOut, freqOut); // both peaks land on bin 1 (offsets -1 and -4)
    KEEL_CHECK_EQ(magOut[1], 3.0f);
    KEEL_CHECK_NEAR(freqOut[1], 0.5f, 1e-6f); // the stronger (bin 2, magnitude 2) sets it: 2 * 0.25
}

KEEL_TEST(spectral_peaks_and_oscillator_bank_resynthesise_two_tones) {
    const NonRealtime nrt;
    constexpr uint32_t n = 1024;
    constexpr uint32_t hop = 256;
    std::vector<float> window(n);
    spectral::fillWindow(spectral::WindowShape::Hann, window);
    float windowSum = 0.0f;
    for (const float w : window) {
        windowSum += w;
    }
    const std::vector<float> a = sine(n, 40.3, n, 0.5f);
    const std::vector<float> b = sine(n, 100.7, n, 0.25f);
    std::vector<float> frame(n);
    for (uint32_t i = 0; i < n; ++i) {
        frame[i] = (a[i] + b[i]) * window[i];
    }
    dsp::RealFft fft(nrt, n);
    std::vector<Complex> bins(fft.bins());
    fft.forward(frame, bins);
    spectral::Peak peaks[8];
    const uint32_t found = spectral::pickPeaks(bins, spectral::sineBinMagnitude(0.01f, windowSum), peaks);
    KEEL_REQUIRE_EQ(found, 2u);
    KEEL_CHECK_NEAR(peaks[0].frequency, 40.3f, 0.05f);
    KEEL_CHECK_NEAR(peaks[1].frequency, 100.7f, 0.05f);
    KEEL_CHECK_NEAR(peaks[0].magnitude / peaks[1].magnitude, 2.0f, 0.1f);

    spectral::OscillatorBank bank;
    KEEL_REQUIRE(bank.configure(nrt, 8, n, hop).ok());
    std::vector<float> output(32 * hop, 0.0f);
    const float scale = 2.0f / windowSum;
    for (uint32_t f = 0; f < 32; ++f) {
        bank.setTargets(std::span<const spectral::Peak>(peaks, found), scale);
        bank.render(output.data() + f * hop, hop);
    }
    KEEL_CHECK_EQ(bank.activePartials(), 2u);
    // After the fade-in the output holds both tones at their amplitudes.
    for (uint32_t i = 0; i < n; ++i) {
        frame[i] = output[16 * hop + i] * window[i];
    }
    fft.forward(frame, bins);
    spectral::Peak rendered[2];
    KEEL_REQUIRE_EQ(spectral::pickPeaks(bins, spectral::sineBinMagnitude(0.01f, windowSum), rendered), 2u);
    KEEL_CHECK_NEAR(rendered[0].frequency, 40.3f, 0.1f);
    KEEL_CHECK_NEAR(rendered[0].magnitude * scale, 0.5f, 0.05f);
    KEEL_CHECK_NEAR(rendered[1].frequency, 100.7f, 0.1f);
    KEEL_CHECK_NEAR(rendered[1].magnitude * scale, 0.25f, 0.03f);
    for (uint32_t f = 0; f < 3; ++f) { // fade the peaks out
        bank.setTargets({}, scale);
        bank.render(output.data(), hop);
    }
    KEEL_CHECK_EQ(bank.activePartials(), 0u);
    KEEL_CHECK_REALTIME_SAFE("oscillator bank", [&]() noexcept {
        bank.setTargets(std::span<const spectral::Peak>(peaks, found), scale);
        bank.render(output.data(), hop);
        static_cast<void>(spectral::pickPeaks(bins, 0.0f, peaks));
    });
}

KEEL_TEST(spectral_assign_regions_follows_the_locking_rule) {
    // Two peaks, at bins 2 and 6; the boundary between them is their minimum, bin 4.
    const float twoPeaks[] = {0.0f, 1.0f, 3.0f, 1.0f, 0.5f, 2.0f, 5.0f, 2.0f, 0.0f};
    std::uint32_t peakOf[9] = {};
    spectral::PhaseVocoder::assignRegions(twoPeaks, peakOf);
    const std::uint32_t expected[] = {2, 2, 2, 2, 2, 6, 6, 6, 6};
    for (std::size_t k = 0; k < 9; ++k) {
        KEEL_CHECK_EQ(peakOf[k], expected[k]);
    }
    // A plateau is one peak at its first bin; a ramp and silence have none, so every bin is its own.
    const float plateau[] = {0.0f, 2.0f, 2.0f, 0.0f};
    std::uint32_t plateauPeaks[4] = {9, 9, 9, 9};
    spectral::PhaseVocoder::assignRegions(plateau, plateauPeaks);
    for (const std::uint32_t peak : plateauPeaks) {
        KEEL_CHECK_EQ(peak, 1u);
    }
    const float ramp[] = {0.0f, 1.0f, 2.0f, 3.0f, 4.0f};
    const float silence[] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    for (const std::span<const float> magnitude : {std::span<const float>(ramp), std::span<const float>(silence)}) {
        std::uint32_t own[5] = {9, 9, 9, 9, 9};
        spectral::PhaseVocoder::assignRegions(magnitude, own);
        for (std::uint32_t k = 0; k < 5; ++k) {
            KEEL_CHECK_EQ(own[k], k);
        }
    }
    KEEL_CHECK_REALTIME_SAFE("assignRegions", [&]() noexcept { spectral::PhaseVocoder::assignRegions(twoPeaks, peakOf); });
}

namespace {

/// A stereo pair through two vocoders with the same settings, one per channel, each through its own
/// Stft; returns the two outputs.
struct StereoRun {
    std::vector<float> left;
    std::vector<float> right;
};

StereoRun runStereo(const std::vector<float>& inLeft, const std::vector<float>& inRight, bool locking, float shiftBins,
                    bool carryPhase, uint32_t shiftAfterFrame = 0) {
    const NonRealtime nrt;
    StereoRun out;
    std::vector<float>* outputs[2] = {&out.left, &out.right};
    const std::vector<float>* inputs[2] = {&inLeft, &inRight};
    for (int c = 0; c < 2; ++c) {
        VocoderRig rig;
        if (!rig.configure(nrt, 1024, 256)) {
            return {};
        }
        rig.vocoder.setPhaseLocking(locking);
        rig.shiftBins = shiftBins;
        rig.shiftAfterFrame = shiftAfterFrame;
        rig.carryPhase = carryPhase;
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        if (!stft.configure(nrt, config).ok()) {
            return {};
        }
        *outputs[c] = runStft(stft, *inputs[c], {256}, rig.handler());
    }
    return out;
}

/// runStereo with every frame's spectrum scaled by `ratio` through scaleSpectrum, which writes the maps.
/// A scale is what exposes a frequency estimate that depends on the sign of the input: an unmodified or a
/// shifted spectrum carries the two channels' error as exactly the half turn between them, so they stay
/// anti-phase by accident, while a ratio of 1.5 makes it three quarters of a turn and they no longer
/// cancel.
StereoRun runStereoScaled(const std::vector<float>& inLeft, const std::vector<float>& inRight, bool locking, float ratio) {
    const NonRealtime nrt;
    StereoRun out;
    std::vector<float>* outputs[2] = {&out.left, &out.right};
    const std::vector<float>* inputs[2] = {&inLeft, &inRight};
    for (int c = 0; c < 2; ++c) {
        VocoderRig rig;
        if (!rig.configure(nrt, 1024, 256)) {
            return {};
        }
        rig.vocoder.setPhaseLocking(locking);
        rig.scaleRatio = ratio;
        rig.carryPhase = true;
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        if (!stft.configure(nrt, config).ok()) {
            return {};
        }
        *outputs[c] = runStft(stft, *inputs[c], {256}, rig.handler());
    }
    return out;
}

/// The mono sum's rms against the side's over [start, start + count): the stereo fixture Velocity
/// Magnet gave (EXP-M006): for L = -R the sum must stay far below the side.
float monoOverSide(const StereoRun& run, std::size_t start, std::size_t count) {
    double sum = 0.0;
    double side = 0.0;
    for (std::size_t i = start; i < start + count; ++i) {
        const double m = static_cast<double>(run.left[i]) + static_cast<double>(run.right[i]);
        const double s = static_cast<double>(run.left[i]) - static_cast<double>(run.right[i]);
        sum += m * m;
        side += s * s;
    }
    return static_cast<float>(std::sqrt(sum / std::max(side, 1e-30)));
}

} // namespace

KEEL_TEST(spectral_synthesis_starts_from_the_analysis_phase_so_the_identity_keeps_its_phase) {
    // An unmodified spectrum through the vocoder comes out with its own phases, so the output is the
    // input delayed by the latency - not a tone of the right frequency and amplitude at some other
    // phase - and an anti-phase pair stays anti-phase. Before the accumulators were seeded (2026-09-19)
    // they started at zero and both channels came out the same.
    const std::vector<float> input = sine(24000, 100.3, 1024, 0.5f);
    std::vector<float> inverted = input;
    for (float& v : inverted) {
        v = -v;
    }
    for (const bool locking : {true, false}) {
        const StereoRun run = runStereo(input, inverted, locking, 0.0f, false);
        KEEL_REQUIRE(!run.left.empty());
        double error = 0.0;
        double reference = 0.0;
        for (std::size_t i = 4096; i < 24000; ++i) {
            const double d = static_cast<double>(run.left[i]) - static_cast<double>(input[i - 1023]); // the Stft's latency
            error += d * d;
            reference += static_cast<double>(input[i - 1023]) * static_cast<double>(input[i - 1023]);
        }
        KEEL_CHECK(std::sqrt(error / reference) < 5e-3);
        KEEL_CHECK(monoOverSide(run, 4096, 24000 - 4096) < 1e-3f);
    }
}

KEEL_TEST(spectral_a_relocated_partial_continues_the_phase_of_the_bin_it_came_from) {
    // L carries a tone, R the same tone inverted, and each channel its own noise 48 dB down, so the
    // destination bins hold unrelated phases in the two channels. After eight unshifted frames the
    // spectrum is shifted ten bins. With the map the tone continues from its own bin's accumulator in
    // each channel and stays anti-phase: the mono sum stays far below the side. Without the map it
    // takes the destination bin's accumulator in each channel, which is the noise's, and the pair
    // collapses towards mono - Velocity Magnet's stereo defect (EXP-M006).
    const std::vector<float> tone = sine(24000, 100.3, 1024, 0.5f);
    const std::vector<float> noiseLeft = pseudoRandom(24000, 11u);
    const std::vector<float> noiseRight = pseudoRandom(24000, 29u);
    std::vector<float> left(24000);
    std::vector<float> right(24000);
    for (std::size_t i = 0; i < 24000; ++i) {
        left[i] = tone[i] + 0.004f * noiseLeft[i];
        right[i] = -tone[i] + 0.004f * noiseRight[i];
    }
    for (const bool locking : {true, false}) {
        const StereoRun carried = runStereo(left, right, locking, 10.0f, true, 8);
        const StereoRun dropped = runStereo(left, right, locking, 10.0f, false, 8);
        KEEL_REQUIRE(!carried.left.empty() && !dropped.left.empty());
        const float withMap = monoOverSide(carried, 8192, 24000 - 8192);
        const float withoutMap = monoOverSide(dropped, 8192, 24000 - 8192);
        KEEL_CHECK(withMap < 0.05f);        // -26 dB: the noise's share of the sum
        KEEL_CHECK(withoutMap > 0.3f);      // the tone's channels no longer cancel
        const Tone moved = measureTone(carried.left, 16000, 1024);
        KEEL_CHECK_NEAR(moved.frequencyBins, 110.3f, 0.1f); // and it still moved
    }
}

KEEL_TEST(spectral_a_frequency_estimate_does_not_depend_on_the_sign_of_the_input_after_reset_or_silence) {
    // A bin with no previous phase - on the first frame after reset, or after a frame in which it was exactly
    // zero, whose phase atan2(0, 0) means nothing - has no phase advance to measure. Measured against a
    // previous phase of zero, its estimate is its absolute phase in disguise, and x and -x differ by half a
    // turn: two bins at a hop of a quarter frame. Velocity Magnet measured it (2026-09-27, their D-080 and
    // D-083), since anything carrying those estimates forward broke dual-mono cancellation. Its estimate is
    // its own centre now, the same for either sign; in between, both channels measure the same advance.
    const NonRealtime nrt;
    spectral::PhaseVocoder left;
    spectral::PhaseVocoder right;
    KEEL_REQUIRE(left.configure(nrt, 1024, 256).ok());
    KEEL_REQUIRE(right.configure(nrt, 1024, 256).ok());
    const uint32_t bins = left.bins();
    std::vector<Complex> inLeft(bins);
    std::vector<Complex> inRight(bins);
    const std::vector<Complex> silence(bins, Complex{0.0f, 0.0f});
    std::vector<float> magnitudeLeft(bins);
    std::vector<float> frequencyLeft(bins);
    std::vector<float> magnitudeRight(bins);
    std::vector<float> frequencyRight(bins);
    auto frame = [&](float offsetTurns) {
        for (uint32_t k = 0; k < bins; ++k) {
            const float turns = 0.37f * static_cast<float>(k) + offsetTurns; // an arbitrary phase per bin
            const float re = std::cos(2.0f * std::numbers::pi_v<float> * turns);
            const float im = std::sin(2.0f * std::numbers::pi_v<float> * turns);
            inLeft[k] = Complex{re, im};
            inRight[k] = Complex{-re, -im};
        }
    };
    auto analyseBoth = [&](const std::vector<Complex>& l, const std::vector<Complex>& r) {
        left.analyse(l, magnitudeLeft, frequencyLeft);
        right.analyse(r, magnitudeRight, frequencyRight);
        float worst = 0.0f;
        for (uint32_t k = 0; k < bins; ++k) {
            worst = std::max(worst, std::fabs(frequencyLeft[k] - frequencyRight[k]));
        }
        return worst;
    };
    frame(0.0f);
    const float afterReset = analyseBoth(inLeft, inRight);
    frame(0.11f);
    const float steady = analyseBoth(inLeft, inRight);
    const float inSilence = analyseBoth(silence, silence);
    frame(0.29f);
    const float afterSilence = analyseBoth(inLeft, inRight);
    std::printf("    x against -x, the largest estimate difference in bins: after reset %.4g, steady %.4g, "
                "in silence %.4g, after silence %.4g\n",
                static_cast<double>(afterReset), static_cast<double>(steady), static_cast<double>(inSilence),
                static_cast<double>(afterSilence));
    KEEL_CHECK(afterReset < 1e-3f);
    KEEL_CHECK(steady < 1e-3f);
    KEEL_CHECK(inSilence < 1e-3f);
    KEEL_CHECK(afterSilence < 1e-3f);
}

KEEL_TEST(spectral_an_anti_phase_pair_scaled_after_silence_still_cancels) {
    // Velocity Magnet's fixture for it (their exp_m006_tracked_anti_phase_material_still_cancels): 400 Hz at
    // 48 kHz against its negation, after 0, 24000, 24200 and 24400 samples of exact silence - in a host the
    // material always starts after silence. The spectrum is scaled by 1.5, because a scale is what carries
    // an estimate that depends on the sign into the output: the two channels' half-turn error becomes three
    // quarters of a turn, and from then on they are a quarter turn out of anti-phase for good. The bound is
    // theirs.
    const std::vector<float> tone = sine(24000, 400.0 * 1024.0 / 48000.0, 1024, 0.5f);
    for (const std::size_t lead : {std::size_t{0}, std::size_t{24000}, std::size_t{24200}, std::size_t{24400}}) {
        std::vector<float> left(lead + tone.size(), 0.0f);
        std::vector<float> right(lead + tone.size(), 0.0f);
        for (std::size_t i = 0; i < tone.size(); ++i) {
            left[lead + i] = tone[i];
            right[lead + i] = -tone[i];
        }
        for (const bool locking : {true, false}) {
            const StereoRun run = runStereoScaled(left, right, locking, 1.5f);
            KEEL_REQUIRE(!run.left.empty());
            const float ratio = monoOverSide(run, lead + 4096, tone.size() - 4096);
            std::printf("    %zu samples of silence first, locking %s: mono over side %.3g\n", lead,
                        locking ? "on" : "off", static_cast<double>(ratio));
            KEEL_CHECK(ratio < 1e-4f);
        }
    }
}

KEEL_TEST(spectral_a_partial_moving_into_a_bin_left_empty_keeps_its_phase) {
    // An operator that starts every output magnitude at zero and fills only where a partial lands - Velocity
    // Magnet's attraction - empties bins all the time, and a moving partial's edge lands in one every few
    // frames. The bin was silent; the partial was not. Its accumulator must carry on at the moved frequency,
    // not start again from the raw analysis phase. The first version of the silence rule restarted any bin
    // that had been silent, and on their factory presets it moved 18 of 19 fingerprints by up to 6.7 dB in
    // a band (2026-09-27); a restart now needs a source with no phase history as well.
    const NonRealtime nrt;
    spectral::PhaseVocoder vocoder;
    KEEL_REQUIRE(vocoder.configure(nrt, 64, 16).ok());
    const uint32_t bins = vocoder.bins();
    constexpr uint32_t kSource = 10;
    constexpr float kMovedFrequency = 11.3f; // bins: the operator moves it faster than it was analysed
    const float hopTurns = 16.0f / 64.0f;
    std::vector<Complex> in(bins);
    std::vector<Complex> out(bins);
    std::vector<float> magnitude(bins);
    std::vector<float> frequency(bins);
    std::vector<float> outMagnitude(bins);
    std::vector<float> outFrequency(bins);
    std::vector<float> outPhase(bins);
    std::vector<std::uint32_t> from(bins);
    std::vector<std::uint32_t> to(bins);
    float expected = 0.0f;
    float worst = 0.0f;
    for (uint32_t n = 0; n < 24; ++n) {
        // One partial at bin 10, its phase advancing at exactly 10 bins per hop.
        const float phase = 0.123f + static_cast<float>(n) * 10.0f * hopTurns;
        std::fill(in.begin(), in.end(), Complex{0.0f, 0.0f});
        in[kSource] = Complex{std::cos(2.0f * std::numbers::pi_v<float> * phase), std::sin(2.0f * std::numbers::pi_v<float> * phase)};
        vocoder.analyse(in, magnitude, frequency);
        // The partial lands on a different output bin each frame; every other output bin is exactly zero.
        const uint32_t target = 14 + n % 3;
        std::fill(outMagnitude.begin(), outMagnitude.end(), 0.0f);
        std::fill(outFrequency.begin(), outFrequency.end(), 0.0f);
        std::fill(outPhase.begin(), outPhase.end(), 0.0f);
        std::fill(from.begin(), from.end(), bins); // out of range: nothing lands there
        std::fill(to.begin(), to.end(), bins);     // out of range: rendered nowhere
        from[target] = kSource;
        to[kSource] = target;
        outMagnitude[target] = magnitude[kSource];
        outFrequency[target] = kMovedFrequency;
        outPhase[target] = vocoder.analysisPhase()[kSource]; // the phase passed is the source's raw one
        vocoder.synthesise(outMagnitude, outFrequency, out, outPhase, {}, from, to);
        const float accumulated = vocoder.synthesisPhase()[kSource];
        if (n == 0) {
            expected = accumulated; // the first frame seeds every accumulator
            continue;
        }
        expected += kMovedFrequency * hopTurns;
        expected -= std::round(expected);
        const float d = accumulated - expected;
        worst = std::max(worst, std::fabs(d - std::round(d)));
    }
    std::printf("    a partial moved into an emptied bin every frame: its accumulator is at most %.3g turns from "
                "carrying on at the moved frequency\n",
                static_cast<double>(worst));
    KEEL_CHECK(worst < 1e-4f);
}

KEEL_TEST(spectral_an_unmodified_spectrum_after_silence_reproduces_its_input) {
    // The identity after exact silence, as after reset (the synthesis-seed test above): the output is the
    // input delayed by the Stft's latency. A bin that comes out of silence has no phase history, so its
    // phase has to be its own analysis phase, and an anti-phase pair stays one.
    const std::vector<float> tone = sine(24000, 400.0 * 1024.0 / 48000.0, 1024, 0.5f);
    for (const std::size_t lead : {std::size_t{0}, std::size_t{24000}, std::size_t{24200}, std::size_t{24400}}) {
        std::vector<float> left(lead + tone.size(), 0.0f);
        std::vector<float> right(lead + tone.size(), 0.0f);
        for (std::size_t i = 0; i < tone.size(); ++i) {
            left[lead + i] = tone[i];
            right[lead + i] = -tone[i];
        }
        for (const bool locking : {true, false}) {
            const StereoRun run = runStereo(left, right, locking, 0.0f, false);
            KEEL_REQUIRE(!run.left.empty());
            double error = 0.0;
            double reference = 0.0;
            for (std::size_t i = lead + 4096; i < lead + tone.size(); ++i) {
                const double d = static_cast<double>(run.left[i]) - static_cast<double>(left[i - 1023]); // the Stft's latency
                error += d * d;
                reference += static_cast<double>(left[i - 1023]) * static_cast<double>(left[i - 1023]);
            }
            const double relative = std::sqrt(error / reference);
            const float ratio = monoOverSide(run, lead + 4096, tone.size() - 4096);
            std::printf("    %zu samples of silence first, locking %s: error against the input %.3g, mono over "
                        "side %.3g\n",
                        lead, locking ? "on" : "off", relative, static_cast<double>(ratio));
            KEEL_CHECK(relative < 5e-3);
            KEEL_CHECK(ratio < 1e-4f);
        }
    }
}

KEEL_TEST(spectral_the_accumulators_equal_the_analysis_phases_for_an_unmodified_spectrum) {
    // The invariant behind the seed rule, read through synthesisPhase(): after the first frame the
    // accumulators are the analysis phases, and after a second frame whose phases advanced by any
    // amount they still are, because a frequency is that advance per hop.
    const NonRealtime nrt;
    spectral::PhaseVocoder vocoder;
    KEEL_REQUIRE(vocoder.configure(nrt, 64, 16).ok());
    const uint32_t bins = vocoder.bins();
    std::vector<Complex> in(bins, Complex{0.0f, 0.0f});
    std::vector<Complex> out(bins);
    std::vector<float> magnitude(bins);
    std::vector<float> frequency(bins);
    auto frame = [&](float offsetTurns) {
        for (uint32_t k = 0; k < bins; ++k) {
            const float turns = 0.37f * static_cast<float>(k) + offsetTurns; // an arbitrary phase per bin
            in[k] = Complex{std::cos(2.0f * std::numbers::pi_v<float> * turns), std::sin(2.0f * std::numbers::pi_v<float> * turns)};
        }
    };
    KEEL_REQUIRE_EQ(vocoder.synthesisPhase().size(), static_cast<std::size_t>(bins));
    auto agree = [&]() -> float {
        const std::span<const float> synthesis = vocoder.synthesisPhase();
        const std::span<const float> analysis = vocoder.analysisPhase();
        float worst = 0.0f;
        for (uint32_t k = 0; k < bins; ++k) {
            const float d = synthesis[k] - analysis[k];
            worst = std::max(worst, std::fabs(d - std::round(d)));
        }
        return worst;
    };
    frame(0.0f);
    vocoder.analyse(in, magnitude, frequency);
    vocoder.synthesise(magnitude, frequency, out);
    KEEL_CHECK(agree() < 1e-5f);
    frame(0.123f);
    vocoder.analyse(in, magnitude, frequency);
    vocoder.synthesise(magnitude, frequency, out);
    KEEL_CHECK(agree() < 1e-4f);
}

KEEL_TEST(spectral_an_unmodified_spectrum_does_not_drift_from_its_input_with_time) {
    // Velocity Magnet's K-9 (2026-09-27): the identity's null against the delayed input grew with time and
    // with frequency - through their engine at 2048/512 and 48 kHz, 8 kHz read 1.5e-3 at 1 s and 1.5e-2 at
    // 10 s, while 12 kHz, exactly bin 512, read 1e-7 at both. A steady tone's frequency was rounded to a
    // float the same way every frame, as its bin plus a small deviation, and the synthesis advanced by the
    // rounded value, so the phase walked away by a fixed amount a frame. Harmless alone; a product that
    // mixes the vocoder's output with its own exact dry signal combs slowly against it. Their fixture:
    // sines at 1, 8 and 12 kHz for 11 s, the error over 8192 samples at 1 s and at 10 s, locked and free.
    // Before: 1.69e-4 and 1.67e-3 at 1 kHz, 1.52e-3 and 1.50e-2 at 8 kHz, 1.03e-7 at 12 kHz, the same
    // growth locked. After: 8.7e-7 and 9.0e-7, 6.7e-6 and 7.1e-6, 9.0e-8. A one-off run of 61 s read
    // 6.7e-6, 7.1e-6, 7.1e-6 and 6.7e-6 at 1, 10, 30 and 60 s for 8 kHz, and 1.1e-5 throughout for 17 kHz.
    constexpr uint32_t kFft = 2048;
    constexpr uint32_t kHop = 512;
    constexpr std::size_t kLength = 48000 * 11;
    constexpr std::size_t kLatency = kFft - 1;
    auto errorAt = [](const std::vector<float>& output, const std::vector<float>& input, std::size_t at) {
        double error = 0.0;
        double reference = 0.0;
        for (std::size_t n = at; n < at + 8192; ++n) {
            const double d = static_cast<double>(output[n]) - static_cast<double>(input[n - kLatency]);
            error += d * d;
            reference += static_cast<double>(input[n - kLatency]) * static_cast<double>(input[n - kLatency]);
        }
        return std::sqrt(error / reference);
    };
    const NonRealtime nrt;
    for (const bool locking : {false, true}) {
        for (const double hertz : {1000.0, 8000.0, 12000.0}) {
            const std::vector<float> input = sine(kLength, hertz * kFft / 48000.0, kFft, 0.25f);
            VocoderRig rig;
            KEEL_REQUIRE(rig.configure(nrt, kFft, kHop));
            rig.vocoder.setPhaseLocking(locking);
            spectral::Stft stft;
            spectral::StftConfig config;
            config.fftSize = kFft;
            config.hop = kHop;
            KEEL_REQUIRE(stft.configure(nrt, config).ok());
            const std::vector<float> output = runStft(stft, input, {kHop}, rig.handler());
            KEEL_REQUIRE(output.size() == kLength);
            const double atOne = errorAt(output, input, 48000);
            const double atTen = errorAt(output, input, 480000);
            std::printf("    %5.0f Hz, locking %s: error against the delayed input %.3g at 1 s, %.3g at 10 s\n", hertz,
                        locking ? "on " : "off", atOne, atTen);
            KEEL_CHECK(atOne < 5e-5);
            KEEL_CHECK(atTen < 5e-5);
            KEEL_CHECK(atTen < 1.5 * atOne + 1e-7); // no growth: the old rounding grew tenfold here
        }
    }
}

KEEL_TEST(spectral_a_merge_leaves_every_contributor_with_one_phase) {
    // Two input bins land on one output bin and the operator's winner alternates every frame. With
    // `to` given, the output bin's phase advances by its frequency every frame - the contributors
    // leave each frame with the merged bin's phase, and the bin keeps last frame's source while it
    // still lands there - so nothing jumps. Without it the loser's accumulator goes stale and the
    // output jumps whenever the winner changes: Velocity Magnet's mono cost on merged partials
    // (their EXP-M003 N=3 collapse, 2026-09-19).
    const NonRealtime nrt;
    constexpr uint32_t kFft = 64;
    constexpr uint32_t kHop = 16;
    constexpr uint32_t kTarget = 10;
    constexpr float kFrequency = 10.25f;
    constexpr float kAdvance = kFrequency * kHop / kFft; // turns per hop
    for (const bool synchronised : {true, false}) {
        spectral::PhaseVocoder vocoder;
        KEEL_REQUIRE(vocoder.configure(nrt, kFft, kHop).ok());
        vocoder.setPhaseLocking(false);
        const uint32_t bins = vocoder.bins();
        std::vector<Complex> in(bins, Complex{0.0f, 0.0f});
        std::vector<Complex> out(bins);
        std::vector<float> magnitude(bins);
        std::vector<float> frequency(bins);
        std::vector<uint32_t> from(bins, spectral::PhaseVocoder::kNoSource);
        std::vector<uint32_t> to(bins, spectral::PhaseVocoder::kNoSource);
        // Two partials at bins 8 and 12, at phases 0.1 and 0.6 turns.
        in[8] = Complex{std::cos(0.2f * std::numbers::pi_v<float>), std::sin(0.2f * std::numbers::pi_v<float>)};
        in[12] = Complex{std::cos(1.2f * std::numbers::pi_v<float>), std::sin(1.2f * std::numbers::pi_v<float>)};
        float previous = 0.0f;
        float worstJump = 0.0f;
        for (int frame = 0; frame < 12; ++frame) {
            vocoder.analyse(in, magnitude, frequency);
            // The operator: both land on kTarget at kFrequency; the strongest alternates.
            std::fill(magnitude.begin(), magnitude.end(), 0.0f);
            magnitude[kTarget] = 1.0f;
            frequency[kTarget] = kFrequency;
            from[kTarget] = frame % 2 == 0 ? 8u : 12u;
            to[8] = kTarget;
            to[12] = kTarget;
            vocoder.synthesise(magnitude, frequency, out, {}, {}, from,
                               synchronised ? std::span<const uint32_t>(to) : std::span<const uint32_t>{});
            const float phase = std::atan2(out[kTarget].im, out[kTarget].re) / (2.0f * std::numbers::pi_v<float>);
            if (frame >= 2) {
                const float advance = phase - previous;
                const float error = advance - kAdvance;
                worstJump = std::max(worstJump, std::fabs(error - std::round(error)));
            }
            previous = phase;
        }
        if (synchronised) {
            KEEL_CHECK(worstJump < 1e-3f);
        } else {
            KEEL_CHECK(worstJump > 0.05f);
        }
    }
}

namespace {

/// One destination bin, one partial at a time: partial A (bin 100.3) on even frames and partial B
/// (bin 120.3) on odd frames when alternating, A on every frame otherwise, both rendered at 110.3.
/// Concentration is held at one partial per destination while every frame is a takeover.
struct TakeoverRig {
    spectral::PhaseVocoder vocoder;
    std::vector<float> magnitude;
    std::vector<float> frequency;
    std::vector<float> outMagnitude;
    std::vector<float> outFrequency;
    std::vector<std::uint32_t> from;
    std::vector<std::uint32_t> to;
    bool alternate = false;
    uint32_t frame = 0;

    [[nodiscard]] bool configure(const NonRealtime& nrt) {
        if (!vocoder.configure(nrt, 1024, 256).ok()) {
            return false;
        }
        vocoder.setPhaseLocking(false);
        const uint32_t bins = vocoder.bins();
        magnitude.assign(bins, 0.0f);
        frequency.assign(bins, 0.0f);
        outMagnitude.assign(bins, 0.0f);
        outFrequency.assign(bins, 0.0f);
        from.assign(bins, spectral::PhaseVocoder::kNoSource);
        to.assign(bins, spectral::PhaseVocoder::kNoSource);
        return true;
    }
    static void process(void* context, uint32_t, std::span<Complex> bins) noexcept {
        auto* rig = static_cast<TakeoverRig*>(context);
        rig->vocoder.analyse(bins, rig->magnitude, rig->frequency);
        const uint32_t source = rig->alternate && rig->frame % 2 == 1 ? 120u : 100u;
        for (std::size_t k = 0; k < rig->outMagnitude.size(); ++k) {
            rig->outMagnitude[k] = 0.0f;
            rig->from[k] = spectral::PhaseVocoder::kNoSource;
            rig->to[k] = spectral::PhaseVocoder::kNoSource;
        }
        rig->outMagnitude[110] = rig->magnitude[source];
        rig->outFrequency[110] = 110.3f;
        rig->from[110] = source;
        rig->to[source] = 110;
        rig->vocoder.synthesise(rig->outMagnitude, rig->outFrequency, bins, {}, {}, rig->from, rig->to);
        ++rig->frame;
    }
    spectral::FrameHandler handler() noexcept { return spectral::FrameHandler{&TakeoverRig::process, this}; }
};

/// The output level of the takeover rig for A + B, B starting `relativeTurns` ahead of A.
float takeoverLevel(float relativeTurns, bool alternate) {
    const NonRealtime nrt;
    std::vector<float> input(24000);
    for (std::size_t i = 0; i < input.size(); ++i) {
        const double t = static_cast<double>(i) / 1024.0;
        input[i] = 0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * 100.3 * t)) +
                   0.5f * static_cast<float>(std::sin(2.0 * std::numbers::pi * (120.3 * t + static_cast<double>(relativeTurns))));
    }
    TakeoverRig rig;
    if (!rig.configure(nrt)) {
        return -1.0f;
    }
    rig.alternate = alternate;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = 1024;
    config.hop = 256;
    if (!stft.configure(nrt, config).ok()) {
        return -1.0f;
    }
    const std::vector<float> output = runStft(stft, input, {256}, rig.handler());
    return rms(output, 8192, 24000 - 8192);
}

} // namespace

KEEL_TEST(spectral_a_takeover_costs_by_the_phase_between_leaver_and_newcomer_not_by_count) {
    // A partial that replaces another at a bin renders from its own accumulator, so the bin's output
    // jumps by the phase between the two. Here that phase is set by hand: A's and B's bins are 20
    // apart, five turns per hop, so the phase between them stays what they start with. At half a turn
    // the newcomer continues the leaver's progression and the level is the stable reference's; at
    // none the output flips every frame and the overlap-add cancels; a quarter turn sits between.
    // So a takeover's cost is set by that phase, not by the count of takeovers - which is what
    // Velocity Magnet's response sweep found (takeovers up fourfold, loss down 0.8 dB, 2026-09-19).
    const float stable = takeoverLevel(0.0f, false);
    const float continued = takeoverLevel(0.5f, true);
    const float quarter = takeoverLevel(0.25f, true);
    const float opposed = takeoverLevel(0.0f, true);
    KEEL_REQUIRE(stable > 0.0f && continued >= 0.0f && quarter >= 0.0f && opposed >= 0.0f);
    KEEL_CHECK(continued / stable > 0.95f);
    KEEL_CHECK(quarter / stable > 0.4f);
    KEEL_CHECK(quarter / stable < 0.95f);
    KEEL_CHECK(opposed / stable < 0.3f);
}

namespace {

/// Velocity Magnet's weak-claim fixture (their EXP-M036), in bins: a partial at bin 100.3. Its lobe,
/// bins 94 to 106, renders where it is until `stepFrame` and 20 bins up from then on; every other bin
/// renders itself, so the bins the lobe moves onto - its own far sidelobes - still claim themselves. Where
/// contributors meet, the strongest is named and the magnitudes add as powers. Phase locking is off, as in
/// their fixture. From `freezeAtFrame` on (0: never) the rig relocates the frame it held there rather than
/// the live one, and passes the held magnitudes to weigh the claims when `weighHeld` is set.
/// `productShare` releases weak claims before synthesis as Velocity Magnet's product did (their
/// releaseWeakLandings, copied below), for a vocoder that counts every claim.
struct ClaimRig {
    static constexpr uint32_t kLobeFirst = 94;
    static constexpr uint32_t kLobeLast = 106;
    static constexpr uint32_t kMove = 20;
    spectral::PhaseVocoder vocoder;
    std::vector<float> magnitude;
    std::vector<float> frequency;
    std::vector<float> heldMagnitude;
    std::vector<float> heldFrequency;
    std::vector<float> heldPhase;
    std::vector<float> outMagnitude;
    std::vector<float> outFrequency;
    std::vector<float> outPhase;
    std::vector<std::uint32_t> from;
    std::vector<std::uint32_t> to;
    uint32_t frame = 0;
    uint32_t stepFrame = 0;
    uint32_t freezeAtFrame = 0;
    bool weighHeld = false;
    bool landingMap = true;
    float productShare = 0.0f;
    std::uint64_t released = 0; // claims the product's release gave up over the run

    [[nodiscard]] bool configure(const NonRealtime& nrt, float landingShare) {
        if (!vocoder.configure(nrt, 1024, 256).ok()) {
            return false;
        }
        vocoder.setPhaseLocking(false);
        vocoder.setLandingShare(landingShare);
        const uint32_t bins = vocoder.bins();
        magnitude.assign(bins, 0.0f);
        frequency.assign(bins, 0.0f);
        heldMagnitude.assign(bins, 0.0f);
        heldFrequency.assign(bins, 0.0f);
        heldPhase.assign(bins, 0.0f);
        outMagnitude.assign(bins, 0.0f);
        outFrequency.assign(bins, 0.0f);
        outPhase.assign(bins, 0.0f);
        from.assign(bins, spectral::PhaseVocoder::kNoSource);
        to.assign(bins, spectral::PhaseVocoder::kNoSource);
        return true;
    }

    /// Velocity Magnet's release, as their product ran it before synthesise (EXP-M036, 2026-09-27).
    static uint32_t productRelease(std::span<const float> magnitudeIn, std::span<const std::uint32_t> fromIn,
                                   std::span<std::uint32_t> toInOut, float share) noexcept {
        if (!(share > 0.0f)) {
            return 0;
        }
        uint32_t count = 0;
        const std::size_t n = std::min(magnitudeIn.size(), toInOut.size());
        for (std::size_t k = 0; k < n; ++k) {
            const std::uint32_t t = toInOut[k];
            if (t >= fromIn.size()) {
                continue;
            }
            const std::uint32_t winner = fromIn[t];
            if (winner < magnitudeIn.size() && magnitudeIn[k] < share * magnitudeIn[winner]) {
                toInOut[k] = spectral::PhaseVocoder::kNoSource;
                ++count;
            }
        }
        return count;
    }

    static void process(void* context, uint32_t, std::span<Complex> bins) noexcept {
        auto* rig = static_cast<ClaimRig*>(context);
        rig->vocoder.analyse(bins, rig->magnitude, rig->frequency);
        if (rig->freezeAtFrame != 0 && rig->frame == rig->freezeAtFrame) {
            rig->heldMagnitude = rig->magnitude; // same size: no allocation
            rig->heldFrequency = rig->frequency;
            const std::span<const float> analysed = rig->vocoder.analysisPhase();
            std::copy(analysed.begin(), analysed.end(), rig->heldPhase.begin());
        }
        const bool held = rig->freezeAtFrame != 0 && rig->frame >= rig->freezeAtFrame;
        const std::vector<float>& mag = held ? rig->heldMagnitude : rig->magnitude;
        const std::vector<float>& freq = held ? rig->heldFrequency : rig->frequency;
        const std::span<const float> phase = held ? std::span<const float>(rig->heldPhase) : rig->vocoder.analysisPhase();
        const bool moved = rig->frame >= rig->stepFrame;
        const auto n = static_cast<uint32_t>(mag.size());
        for (uint32_t k = 0; k < n; ++k) {
            rig->outMagnitude[k] = 0.0f;
            rig->outFrequency[k] = static_cast<float>(k);
            rig->outPhase[k] = 0.0f;
            rig->from[k] = spectral::PhaseVocoder::kNoSource;
        }
        for (uint32_t k = 0; k < n; ++k) {
            const bool lobe = moved && k >= kLobeFirst && k <= kLobeLast;
            const uint32_t t = lobe ? k + kMove : k;
            rig->to[k] = t;
            const uint32_t named = rig->from[t];
            if (named == spectral::PhaseVocoder::kNoSource || mag[k] > mag[named]) {
                rig->from[t] = k;
                rig->outFrequency[t] = lobe ? freq[k] + static_cast<float>(kMove) : freq[k];
                rig->outPhase[t] = phase[k];
            }
            rig->outMagnitude[t] = std::sqrt(rig->outMagnitude[t] * rig->outMagnitude[t] + mag[k] * mag[k]);
        }
        rig->released += productRelease(mag, rig->from, rig->to, rig->productShare);
        rig->vocoder.synthesise(rig->outMagnitude, rig->outFrequency, bins, rig->outPhase, {}, rig->from,
                                rig->landingMap ? std::span<const std::uint32_t>(rig->to) : std::span<const std::uint32_t>{},
                                rig->weighHeld && held ? std::span<const float>(rig->heldMagnitude) : std::span<const float>{});
        ++rig->frame;
    }
    spectral::FrameHandler handler() noexcept { return spectral::FrameHandler{&ClaimRig::process, this}; }
};

struct ClaimArm {
    uint32_t stepFrame = 0;
    float landingShare = spectral::PhaseVocoder::kDefaultLandingShare;
    bool landingMap = true;
    float productShare = 0.0f;
    uint32_t freezeAtFrame = 0;
    bool weighHeld = false;
};

struct ClaimRun {
    std::vector<float> output;
    std::uint64_t released = 0;
};

constexpr std::size_t kClaimLength = 24576;

/// The partial at bin 100.3, over noise of peak `noise` if that is not zero, and silent from `silentFrom`
/// on (0: never).
std::vector<float> claimInput(std::size_t silentFrom, float noise = 0.0f) {
    std::vector<float> input = sine(kClaimLength, 100.3, 1024, 0.5f);
    const std::vector<float> floorNoise = pseudoRandom(input.size(), 11u);
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = silentFrom != 0 && i >= silentFrom ? 0.0f : input[i] + 2.0f * noise * floorNoise[i];
    }
    return input;
}

ClaimRun runClaims(const std::vector<float>& input, const ClaimArm& arm) {
    const NonRealtime nrt;
    ClaimRun run;
    ClaimRig rig;
    if (!rig.configure(nrt, arm.landingShare)) {
        return run;
    }
    rig.stepFrame = arm.stepFrame;
    rig.landingMap = arm.landingMap;
    rig.productShare = arm.productShare;
    rig.freezeAtFrame = arm.freezeAtFrame;
    rig.weighHeld = arm.weighHeld;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = 1024;
    config.hop = 256;
    if (!stft.configure(nrt, config).ok()) {
        return run;
    }
    run.output = runStft(stft, input, {256}, rig.handler());
    run.released = rig.released;
    return run;
}

/// The level over the second half of a run, long after any step.
float claimLevel(const ClaimRun& run) {
    return run.output.size() == kClaimLength ? rms(run.output, kClaimLength / 2, kClaimLength / 2) : -1.0f;
}

float decibels(float ratio) {
    return 20.0f * std::log10(std::max(ratio, 1e-9f));
}

} // namespace

KEEL_TEST(spectral_a_partial_moved_onto_bins_that_claim_themselves_keeps_its_level) {
    // Velocity Magnet's EXP-M036 (2026-09-27): raise their attraction from zero and a partial's lobe moves
    // onto bins that were rendering themselves and still claim themselves. Counting every claim, each of
    // those output bins kept its own bin as its source, and the lobe came out with those bins' phase
    // histories, out of shape and down for as long as it stayed: 11 dB in their lab, 5 dB in their
    // plug-in. Weighed, a claim under a quarter of the lobe bin named there is given up and the lobe
    // renders from its own accumulators. The reference moves the lobe from the first frame; without `to`
    // there is no claim to keep, and the level was always right. The tone is pure, as in their fixture:
    // the bins it lands on hold its own far sidelobes, whose phases alternate unlike a lobe's, and the loss
    // was 14.17 dB here for moves of 20, 40 and 80 bins alike. Over noise 56 dB below the tone it was 0.17,
    // 6.70 and 0.11 dB for those three moves, set by the noise's phases where the lobe lands (with the noise
    // 20 dB louder, 0.10, 6.52 and 0.10); weighed, nothing in any of the nine.
    const std::vector<float> input = claimInput(0);
    ClaimArm fromTheStart;
    ClaimArm everyClaim;
    everyClaim.stepFrame = 16;
    everyClaim.landingShare = 0.0f;
    ClaimArm weighed;
    weighed.stepFrame = 16;
    ClaimArm noMap;
    noMap.stepFrame = 16;
    noMap.landingMap = false;
    const float reference = claimLevel(runClaims(input, fromTheStart));
    const float counted = claimLevel(runClaims(input, everyClaim));
    const float kept = claimLevel(runClaims(input, weighed));
    const float unmapped = claimLevel(runClaims(input, noMap));
    KEEL_REQUIRE(reference > 0.0f && counted >= 0.0f && kept >= 0.0f && unmapped >= 0.0f);
    std::printf("    moved at frame 16 onto bins that claim themselves, against moved from the start (rms %.4f): every "
                "claim counted %+.2f dB, weighed %+.3f dB, no landing map %+.3f dB\n",
                static_cast<double>(reference), static_cast<double>(decibels(counted / reference)),
                static_cast<double>(decibels(kept / reference)), static_cast<double>(decibels(unmapped / reference)));
    KEEL_CHECK(counted < 0.5f * reference);
    KEEL_CHECK(std::fabs(kept / reference - 1.0f) < 0.02f);
    KEEL_CHECK(std::fabs(unmapped / reference - 1.0f) < 0.02f);
}

KEEL_TEST(spectral_the_vocoder_weighs_claims_to_the_sample_as_velocity_magnet_released_them) {
    // The rule came from Velocity Magnet's product, which released weak claims itself before synthesis and
    // measured it there (EXP-M036). Their release into a vocoder that counts every claim, against the
    // vocoder weighing them: the same samples, so the product can drop its own release without moving a
    // pin. The release's count shows the comparison is not vacuous. On the pure tone and over noise.
    for (const float noise : {0.0f, 0.001f}) {
        const std::vector<float> input = claimInput(0, noise);
        ClaimArm product;
        product.stepFrame = 16;
        product.landingShare = 0.0f;
        product.productShare = spectral::PhaseVocoder::kDefaultLandingShare;
        ClaimArm vocoder;
        vocoder.stepFrame = 16;
        const ClaimRun released = runClaims(input, product);
        const ClaimRun weighed = runClaims(input, vocoder);
        KEEL_REQUIRE(released.output.size() == kClaimLength && weighed.output.size() == kClaimLength);
        std::size_t differing = 0;
        for (std::size_t i = 0; i < kClaimLength; ++i) {
            differing += released.output[i] != weighed.output[i] ? 1u : 0u;
        }
        std::printf("    noise peak %.3f: the product's release gave up %llu claims over the run; %zu of %zu samples "
                    "differ\n",
                    static_cast<double>(noise), static_cast<unsigned long long>(released.released), differing,
                    kClaimLength);
        KEEL_CHECK(released.released > 0u);
        KEEL_CHECK(released.output == weighed.output);
    }

    spectral::PhaseVocoder setting;
    KEEL_CHECK(setting.landingShare() == spectral::PhaseVocoder::kDefaultLandingShare);
    setting.setLandingShare(0.1f);
    KEEL_CHECK(setting.landingShare() == 0.1f);
    setting.setLandingShare(-1.0f);
    KEEL_CHECK(setting.landingShare() == 0.0f);
    setting.setLandingShare(3.0f);
    KEEL_CHECK(setting.landingShare() == 1.0f);
    setting.setLandingShare(std::numeric_limits<float>::quiet_NaN());
    KEEL_CHECK(setting.landingShare() == 0.0f);
}

KEEL_TEST(spectral_a_held_frame_weighs_its_claims_by_the_magnitudes_held_with_it) {
    // A frame held and relocated with `to` weighs its claims by the magnitudes held with it, which it
    // passes; the last analysed frame's may be anything. Here the live input falls silent under the held
    // frame, so they weigh nothing and every claim counts again. The freeze example relocates held frames.
    const std::vector<float> input = claimInput(4096);
    ClaimArm fromTheStart;
    fromTheStart.freezeAtFrame = 8;
    fromTheStart.weighHeld = true;
    ClaimArm weighed = fromTheStart;
    weighed.stepFrame = 32; // long after the live input fell silent
    ClaimArm unweighed = weighed;
    unweighed.weighHeld = false;
    const float reference = claimLevel(runClaims(input, fromTheStart));
    const float kept = claimLevel(runClaims(input, weighed));
    const float counted = claimLevel(runClaims(input, unweighed));
    KEEL_REQUIRE(reference > 0.0f && kept >= 0.0f && counted >= 0.0f);
    std::printf("    a held frame moved at frame 32 over silence, against moved from the start (rms %.4f): weighed by "
                "its own magnitudes %+.3f dB, by the silent live frame's %+.2f dB\n",
                static_cast<double>(reference), static_cast<double>(decibels(kept / reference)),
                static_cast<double>(decibels(counted / reference)));
    KEEL_CHECK(std::fabs(kept / reference - 1.0f) < 0.02f);
    KEEL_CHECK(counted < 0.5f * reference);

    // Weighing is realtime-safe: a frame held, relocated and weighed by its own magnitudes inside the Stft.
    const NonRealtime nrt;
    ClaimRig rig;
    KEEL_REQUIRE(rig.configure(nrt, spectral::PhaseVocoder::kDefaultLandingShare));
    rig.freezeAtFrame = 2;
    rig.stepFrame = 6;
    rig.weighHeld = true;
    spectral::Stft stft;
    spectral::StftConfig config;
    config.fftSize = 1024;
    config.hop = 256;
    KEEL_REQUIRE(stft.configure(nrt, config).ok());
    std::vector<float> signal = claimInput(0);
    signal.resize(4096);
    std::vector<float> output(signal.size(), 0.0f);
    const float* in = signal.data();
    float* out = output.data();
    const spectral::FrameHandler handler = rig.handler();
    KEEL_CHECK_REALTIME_SAFE("stft process with a held frame's claims weighed",
                             [&]() noexcept { stft.process(&in, &out, 4096, handler); });
    KEEL_CHECK(rig.frame > rig.stepFrame);
}

KEEL_TEST(spectral_lock_mask_chooses_per_bin_between_following_and_free) {
    // The same tone rendered five ways: locking with no mask, with a mask of all true, with a mask
    // of all false, locking off, and a mask true only across the tone's lobe. The full masks
    // reproduce the two switch settings bit for bit, and those two differ, so the equalities are
    // not vacuous; the lobe mask matches neither, since the bins outside the lobe run free, and
    // still reproduces the tone.
    const NonRealtime nrt;
    const std::vector<float> input = sine(24000, 100.3, 1024, 0.5f);
    enum Mask { None, AllFalse, AllTrue, LobeOnly };
    auto render = [&](bool locking, Mask mask) {
        VocoderRig rig;
        if (!rig.configure(nrt, 1024, 256)) {
            return std::vector<float>{};
        }
        rig.vocoder.setPhaseLocking(locking);
        if (mask != None) {
            rig.maskEveryBin(mask == AllTrue);
            if (mask == LobeOnly) {
                for (uint32_t k = 96; k <= 105; ++k) {
                    rig.lockFlags[k] = true;
                }
            }
        }
        spectral::Stft stft;
        spectral::StftConfig config;
        config.fftSize = 1024;
        config.hop = 256;
        if (!stft.configure(nrt, config).ok()) {
            return std::vector<float>{};
        }
        return runStft(stft, input, {256}, rig.handler());
    };
    const std::vector<float> locked = render(true, None);
    const std::vector<float> allTrue = render(true, AllTrue);
    const std::vector<float> allFalse = render(true, AllFalse);
    const std::vector<float> unlocked = render(false, None);
    const std::vector<float> lobe = render(true, LobeOnly);
    KEEL_REQUIRE(!locked.empty() && !allTrue.empty() && !allFalse.empty() && !unlocked.empty() && !lobe.empty());
    KEEL_CHECK(allTrue == locked);
    KEEL_CHECK(allFalse == unlocked);
    KEEL_CHECK(locked != unlocked);
    KEEL_CHECK(lobe != locked);
    KEEL_CHECK(lobe != unlocked);
    const Tone tone = measureTone(lobe, 16000, 1024);
    KEEL_CHECK_NEAR(tone.frequencyBins, 100.3f, 0.1f);
    KEEL_CHECK_NEAR(tone.amplitude, 0.5f, 0.05f);
}
