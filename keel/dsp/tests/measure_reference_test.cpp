// The measurement kit (keel/testing/measure, the DSP roadmap's E1) reproduces the numbers the roadmap recorded on
// Keel's own units, each beside the fault it must tell apart. The fourth recorded number, Glass Armonica's decimator
// at Nyquist (-14.1 dB), belongs to Codex's product and is measured in Codex's tree, not here.

#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/oscillator.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/testing/block_plans.hpp>
#include <keel/testing/measure/harmonics.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <numbers>
#include <span>
#include <vector>

using namespace keel;
using namespace keel::testing::measure;

namespace {

constexpr double kRate = 48000.0;

/// The polyBLEP saw on bin `bin` of an n-point analysis, or the naive saw it corrects.
std::vector<float> saw(std::size_t n, std::size_t bin, bool corrected) {
    std::vector<float> out(n);
    if (corrected) {
        dsp::PolyBlepOscillator oscillator;
        oscillator.setWaveform(dsp::Waveform::Saw);
        oscillator.set(binFrequency(kRate, n, bin), kRate);
        oscillator.reset();
        oscillator.process(out.data(), static_cast<std::uint32_t>(n));
        return out;
    }
    for (std::size_t i = 0; i < n; ++i) {
        const double phase = static_cast<double>(i) * static_cast<double>(bin) / static_cast<double>(n);
        out[i] = static_cast<float>(2.0 * (phase - std::floor(phase)) - 1.0);
    }
    return out;
}

/// The hard ADAA clipper's gain at bin `bin`, in its linear region (a sine of 0.25), in dB: the output's level there
/// minus the input's. The first 64 frames settle the clipper's one-sample history before the analysis starts.
double adaaGainDb(std::size_t n, std::size_t bin) {
    constexpr std::size_t kSettle = 64;
    std::vector<float> input(n + kSettle);
    for (std::size_t i = 0; i < input.size(); ++i) {
        input[i] = static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * static_cast<double>(bin) *
                                                      static_cast<double>(i) / static_cast<double>(n)));
    }
    std::vector<float> output(input.size());
    dsp::AdaaClipper<float> clipper(dsp::ClipCurve::Hard);
    clipper.reset();
    clipper.process(input.data(), output.data(), static_cast<std::uint32_t>(input.size()));
    const std::span<const float> in(input.data() + kSettle, n);
    const std::span<const float> out(output.data() + kSettle, n);
    return coherentLevelDb(out, bin) - coherentLevelDb(in, bin);
}

} // namespace

// DSP_DESIGN.md section 2 records the polyBLEP saw at 8004 Hz: worst alias -23.6 dB, naive -9.5 dB; the roadmap asks
// the kit for it within 1 dB. The bin is the oscillator test's own (683 of 4096), so the two measure the same render.
KEEL_TEST(dsp_measure_kit_reads_the_polyblep_saws_worst_alias) {
    constexpr std::size_t n = 4096;
    const std::size_t bin = oddBinNear(kRate, n, 8004.0);
    const HarmonicReport corrected = harmonics(saw(n, bin, true), bin, kRate);
    const HarmonicReport naive = harmonics(saw(n, bin, false), bin, kRate);
    std::printf("    saw on bin %zu (%.1f Hz): worst alias %.2f dB at %.0f Hz, all alias %.2f dB; naive %.2f dB\n", bin,
                binFrequency(kRate, n, bin), corrected.worstInharmonicDb, corrected.worstInharmonicHz,
                corrected.inharmonicDb, naive.worstInharmonicDb);
    KEEL_REQUIRE(corrected.valid && naive.valid);
    KEEL_CHECK_EQ(bin, std::size_t{683});
    KEEL_CHECK_NEAR(corrected.worstInharmonicDb, -23.6, 1.0);
    KEEL_CHECK_NEAR(naive.worstInharmonicDb, -9.5, 1.0);
    KEEL_CHECK(naive.worstInharmonicDb > corrected.worstInharmonicDb + 12.0); // the fault the meter must see
}

// First-order ADAA averages neighbouring samples in its linear region, (1 + z^-1) / 2, whose gain is |cos(pi f / fs)|:
// the roadmap records -1.25 dB at 8 kHz and -11.7 dB at 20 kHz. The kit must read both, and the formula at the bins
// it measured.
KEEL_TEST(dsp_measure_kit_reads_the_adaa_clippers_droop) {
    constexpr std::size_t n = 16384;
    for (const double hz : {8000.0, 20000.0}) {
        const std::size_t bin = oddBinNear(kRate, n, hz);
        const double measured = adaaGainDb(n, bin);
        const double formula =
            20.0 * std::log10(std::fabs(std::cos(std::numbers::pi * binFrequency(kRate, n, bin) / kRate)));
        std::printf("    ADAA hard clip in its linear region at %.1f Hz: %.3f dB (|cos(pi f / fs)| %.3f dB)\n",
                    binFrequency(kRate, n, bin), measured, formula);
        KEEL_CHECK_NEAR(measured, formula, 0.01);
        KEEL_CHECK_NEAR(measured, hz < 10000.0 ? -1.25 : -11.7, hz < 10000.0 ? 0.05 : 0.1);
    }
}

// The block plans moved into the kit (keel/testing/block_plans.hpp) with a copy of keel::dsp's hash, since the kit
// depends on keel/base alone. Every seeded plan and every sample of conformance noise was made with
// keel::dsp::mix64, so the copy must be that hash, bit for bit, or the lift changed what every template renders.
KEEL_TEST(dsp_measure_kit_block_plans_hash_is_keel_dsps) {
    std::uint64_t hashesDiffering = 0;
    std::uint64_t x = 0x0123456789ABCDEFull;
    for (std::uint32_t i = 0; i < 1000000; ++i) {
        x = dsp::mix64(x + dsp::kHashGamma); // a walk over the 64-bit space
        hashesDiffering += testing::planHash(x) != dsp::mix64(x) ? 1u : 0u;
    }
    for (const std::uint64_t edge : {std::uint64_t{0}, std::uint64_t{1}, ~std::uint64_t{0}, std::uint64_t{1} << 63, dsp::kHashGamma}) {
        hashesDiffering += testing::planHash(edge) != dsp::mix64(edge) ? 1u : 0u;
    }
    // The seeded sizes and the noise, recomputed as tests/conformance/common/block_plans.hpp computed them before.
    std::uint64_t sizesDiffering = 0;
    std::uint64_t noiseDiffering = 0;
    for (const std::uint64_t seed : {0x5EEDull, 7ull, 0ull}) {
        for (std::uint64_t index = 0; index < 509; ++index) {
            const std::uint64_t h = dsp::mix64(dsp::mix64(seed ^ dsp::kHashGamma) ^ (index + 1));
            for (const std::uint32_t range : {1u, 8u, 128u, 512u}) {
                const auto before = static_cast<std::uint32_t>((h >> 32) % range);
                sizesDiffering += testing::seededBelow(seed, index, range) != before ? 1u : 0u;
            }
        }
    }
    for (std::uint32_t channel = 0; channel < 4; ++channel) {
        for (std::uint64_t frame = 0; frame < 4096; ++frame) {
            const std::uint64_t h = dsp::mix64(((frame + 1) * dsp::kHashGamma) ^ dsp::mix64(channel + 0x51ull));
            const double before = static_cast<double>(h >> 11) * 0x1p-53 - 0.5;
            noiseDiffering += testing::sameBits(testing::conformanceNoise(channel, frame), before) ? 0u : 1u;
        }
    }
    std::printf("    the kit's hash against keel::dsp::mix64 over 1,000,005 values: %llu differ; seeded sizes %llu, noise "
                "%llu\n",
                static_cast<unsigned long long>(hashesDiffering), static_cast<unsigned long long>(sizesDiffering),
                static_cast<unsigned long long>(noiseDiffering));
    KEEL_CHECK_EQ(testing::kPlanGamma, dsp::kHashGamma);
    KEEL_CHECK_EQ(hashesDiffering, std::uint64_t{0});
    KEEL_CHECK_EQ(sizesDiffering, std::uint64_t{0});
    KEEL_CHECK_EQ(noiseDiffering, std::uint64_t{0});
}
