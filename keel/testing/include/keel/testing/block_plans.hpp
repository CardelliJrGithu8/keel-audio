#pragma once

#include <keel/base/types.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// What the conformance templates share (docs/REALTIME_SAFETY.md RS-9, RS-12, RS-12b): the block plans a model, unit
// or node is rendered under, a deterministic signal, and bitwise comparison. "Bit-identical" means equal bit
// patterns, so a NaN equals the same NaN and +0 differs from -0. Part of the measurement kit since 2026-10-06 (the
// DSP roadmap's E1), lifted unchanged from tests/conformance/common, which forwards here.
//
// The kit depends on keel/base alone, so the hash behind the seeded plans and the noise is a copy of keel::dsp's
// mix64 rather than a use of it: the same SplitMix64 / Stafford variant-13 finaliser, pinned bit for bit to the
// original by keel/dsp/tests/measure_reference_test.cpp, so every plan and every sample of noise is what it was.

namespace keel::testing {

/// keel::dsp::mix64's finaliser, copied so the kit needs no keel/dsp (pinned to it by a test).
[[nodiscard]] constexpr std::uint64_t planHash(std::uint64_t z) noexcept {
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/// keel::dsp::kHashGamma, likewise.
inline constexpr std::uint64_t kPlanGamma = 0x9E3779B97F4A7C15ull;

/// One block plan: call sizes in frames, cycled until the render is complete. A 0 is a
/// zero-frame call. Every plan holds at least one non-zero size.
struct BlockPlan {
    std::string name;
    std::vector<base::Frames> sizes;
};

/// The largest prime not above `limit` (2 for a limit below 3).
[[nodiscard]] inline base::Frames largestPrimeAtMost(base::Frames limit) noexcept {
    for (base::Frames candidate = limit; candidate > 2; --candidate) {
        bool prime = candidate % 2 != 0;
        for (base::Frames divisor = 3; prime && divisor * divisor <= candidate; divisor += 2) {
            prime = candidate % divisor != 0;
        }
        if (prime) {
            return candidate;
        }
    }
    return 2;
}

/// A seeded value in [0, range), counter-based: the same (seed, index) always gives the same value.
[[nodiscard]] inline std::uint32_t seededBelow(std::uint64_t seed, std::uint64_t index, std::uint32_t range) noexcept {
    const std::uint64_t h = planHash(planHash(seed ^ kPlanGamma) ^ (index + 1));
    return range == 0 ? 0u : static_cast<std::uint32_t>((h >> 32) % range);
}

/// The plans every conformance render uses; plans[0] is one frame per call, the reference whose
/// boundaries include every other plan's. Sizes never exceed `maxFrames` (at least 1).
[[nodiscard]] inline std::vector<BlockPlan> standardBlockPlans(base::Frames maxFrames, std::uint64_t seed) {
    const base::Frames top = maxFrames == 0 ? 1u : maxFrames;
    const auto clamp = [top](base::Frames frames) { return frames > top ? top : frames; };
    std::vector<BlockPlan> plans;
    plans.push_back({"single frames", {1}});
    plans.push_back({"maximum blocks", {top}});
    plans.push_back({"two frames", {clamp(2)}});
    plans.push_back({"small primes", {clamp(3), clamp(5), clamp(7), clamp(11), clamp(13)}});
    const base::Frames prime = largestPrimeAtMost(top < 97 ? top : 97);
    plans.push_back({"prime " + std::to_string(prime), {top >= 2 ? prime : 1}});
    plans.push_back({"maximum less one, then one", {top > 1 ? top - 1 : 1, 1}});
    plans.push_back({"zero-frame calls interleaved", {0, clamp(17), 0, 0, 1, 0, top, 0, clamp(31)}});
    BlockPlan random{"seeded random sizes", {}};
    BlockPlan sparse{"seeded random sizes with zero-frame calls", {}};
    for (std::uint64_t i = 0; i < 509; ++i) {
        random.sizes.push_back(1 + seededBelow(seed, i, top));
        const std::uint32_t quarter = top / 4 > 0 ? top / 4 : 1;
        const std::uint32_t pick = seededBelow(seed + 1, i, 8);
        sparse.sizes.push_back(pick == 0 ? 0u : 1 + seededBelow(seed + 2, i, quarter));
    }
    plans.push_back(std::move(random));
    plans.push_back(std::move(sparse));
    return plans;
}

/// Deterministic noise in [-0.5, 0.5) for a (channel, absolute frame) pair.
[[nodiscard]] inline double conformanceNoise(std::uint32_t channel, std::uint64_t frame) noexcept {
    const std::uint64_t h = planHash(((frame + 1) * kPlanGamma) ^ planHash(channel + 0x51ull));
    return static_cast<double>(h >> 11) * 0x1p-53 - 0.5;
}

/// A deterministic programme-like signal: two detuned tones whose level moves in steps every
/// 3 001 frames, plus a little noise; within [-0.9, 0.9]. `cyclesPerFrame` sets the first tone.
[[nodiscard]] inline double conformanceSignal(std::uint32_t channel, std::uint64_t frame,
                                              double cyclesPerFrame = 0.013) noexcept {
    constexpr double kTwoPi = 6.283185307179586;
    const double t = static_cast<double>(frame);
    const double phase = static_cast<double>(channel);
    const double level = 0.25 + 0.2 * static_cast<double>((frame / 3001 + channel) % 4);
    const double tones = std::sin(kTwoPi * cyclesPerFrame * t + phase) +
                         0.5 * std::sin(kTwoPi * cyclesPerFrame * 2.37 * t + 0.5 * phase);
    return level * tones / 1.5 + 0.05 * conformanceNoise(channel, frame);
}

[[nodiscard]] inline bool sameBits(float a, float b) noexcept {
    return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b);
}

[[nodiscard]] inline bool sameBits(double a, double b) noexcept {
    return std::bit_cast<std::uint64_t>(a) == std::bit_cast<std::uint64_t>(b);
}

/// Index of the first element whose bits differ, or the common size when the shorter vector is a
/// bitwise prefix of the other (so equal vectors return their size).
template <class T>
[[nodiscard]] std::size_t firstDifferentBits(const std::vector<T>& a, const std::vector<T>& b) noexcept {
    const std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (!sameBits(a[i], b[i])) {
            return i;
        }
    }
    return n;
}

/// "{3, 5, 7, ...}" for a failure message (at most eight sizes).
[[nodiscard]] inline std::string describeSizes(const std::vector<base::Frames>& sizes) {
    std::string text = "{";
    for (std::size_t i = 0; i < sizes.size() && i < 8; ++i) {
        text += (i == 0 ? "" : ", ") + std::to_string(sizes[i]);
    }
    return text + (sizes.size() > 8 ? ", ...}" : "}");
}

} // namespace keel::testing
