#pragma once

// Deterministic randomness (docs/DSP_DESIGN.md: randomness is a pure function of the absolute
// position, never a shared generator).
//
//   * Rng::derive is a pure hash: (seed, stream, sequence, purpose) -> 64 bits. It is the only
//     sanctioned way to obtain per-item randomness (grain parameters from the grain's sequence
//     number, scheduler decisions from the tick index). No shared mutable generator is ever
//     advanced from more than one place.
//   * Pcg32 is a sequential generator for a single owner whose call order is itself
//     deterministic (a scheduler advanced once per tick on the audio thread).
//
// PERSISTED FORMAT. The exact bit pattern produced by mix64, Rng::derive, hashCombine,
// Rng::unit, Rng::bipolar, Rng::gaussian and Pcg32 is part of every saved sound: a preset's and
// a project's render depends on it. Changing any constant, the order of operations, the bit
// fields that unit/bipolar/gaussian extract, or the polynomials behind fastLog2/fastCos that
// gaussian uses changes how saved work sounds. The golden vectors are frozen in
// keel/dsp/tests/catch/rng_test.cpp and pinned at build time by the static_asserts in
// keel/dsp/src/rng.cpp. In practice the format cannot change: a project's state carries the
// product's own schema version but not Keel's, and nothing records this format (see
// rngFormatVersion), so a change would alter saved projects with no way for Keel to tell them
// apart. A change would first need that record, and a way for older work to sound as it did.
//
// Everything here is real-time safe: constexpr or inline, allocation-free, lock-free, no libm
// transcendental (gaussian uses dsp::fastLog2 / dsp::fastCos and std::sqrt, which is
// IEEE-exact on every platform).

#include <keel/dsp/math.hpp>

#include <bit>
#include <cmath>
#include <cstdint>

namespace keel::dsp {

/// The 64-bit golden-ratio constant used by derive and hashCombine to keep mix64(0) == 0 out
/// of reach. Frozen (see the header comment).
inline constexpr std::uint64_t kHashGamma = 0x9E3779B97F4A7C15ull;

/// The randomness format's version, currently 1, bumped together with any change to the hash
/// chain or the value mappings; a test pins it. NOTHING PERSISTS IT. A preset's envelope records
/// the Keel version it was saved with (`frameworkVersion`), which could stand for it, but a
/// project's state records neither, so the format is frozen in practice (the header comment).
/// The patch-engine session noticed on 2026-10-01 that this said state serialisation records it.
/// Any role, no allocation.
[[nodiscard]] std::uint32_t rngFormatVersion() noexcept;

/// SplitMix64 / Stafford variant-13 finaliser: a bijection on 64-bit values with full
/// avalanche. mix64(0) == 0, so callers always xor or add a constant first. Frozen format.
[[nodiscard]] constexpr std::uint64_t mix64(std::uint64_t z) noexcept
{
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/// Folds a second 64-bit value into a hash (non-commutative). Products use it to build seeds
/// from several identifiers before calling Rng::derive. Frozen format.
[[nodiscard]] constexpr std::uint64_t hashCombine(std::uint64_t seed, std::uint64_t value) noexcept
{
    return mix64(seed ^ (mix64(value) + kHashGamma + (seed << 6) + (seed >> 2)));
}

/// Pure-hash randomness. All members are static, stateless, any role, allocation-free.
struct Rng {
    /// The hash. For a fixed (seed, stream, purpose) the map sequence -> derive is a bijection,
    /// so no two sequence numbers ever collide. Frozen format: the exact chain is
    ///     h = mix64(seed ^ K); h = mix64(h ^ ((stream << 32) | purpose));
    ///     h = mix64(h ^ sequence); return mix64(h + K);   with K = kHashGamma.
    /// Golden vectors are frozen in rng_test.cpp; changing them changes saved sounds.
    [[nodiscard]] static constexpr std::uint64_t derive(std::uint64_t seed, std::uint32_t stream,
                                                        std::uint64_t sequence, std::uint32_t purpose) noexcept
    {
        std::uint64_t h = mix64(seed ^ kHashGamma);
        h = mix64(h ^ ((static_cast<std::uint64_t>(stream) << 32) | static_cast<std::uint64_t>(purpose)));
        h = mix64(h ^ sequence);
        return mix64(h + kHashGamma);
    }

    /// Uniform in [0, 1): the top 24 bits of h times 2^-24. Every result is an exact multiple of
    /// 2^-24; the maximum is 1 - 2^-24 = 0.99999994f, never 1.
    [[nodiscard]] static constexpr float unit(std::uint64_t h) noexcept
    {
        return static_cast<float>(h >> 40) * 0x1p-24f;
    }

    /// Uniform in [-1, 1 - 2^-24]: the top 25 bits of h, offset and scaled. Every result is
    /// exactly representable; bipolar(0) == -1.0f.
    [[nodiscard]] static constexpr float bipolar(std::uint64_t h) noexcept
    {
        return static_cast<float>(static_cast<std::int64_t>(h >> 39) - (std::int64_t{1} << 24)) * 0x1p-24f;
    }

    /// Approximately N(0, 1) by Box-Muller from two 24-bit fields of h: u1 = bits 40..63
    /// (as unit()), u2 = bits 16..39. r = sqrt(-2 ln(1 - u1)) uses fastLog2 and the angle uses
    /// fastCos(u2) (phase in turns), so the value never depends on the platform libm; the
    /// distribution error (< 1e-5 relative) is irrelevant for audio randomness. 1 - u1 lies in
    /// (0, 1], so |result| <= sqrt(2 * 24 * ln 2) = 5.77 and the output is always finite.
    /// Not constexpr (std::sqrt); real-time safe.
    [[nodiscard]] static float gaussian(std::uint64_t h) noexcept
    {
        const float u1 = unit(h);
        const float u2 = static_cast<float>((h >> 16) & 0xFFFFFFu) * 0x1p-24f;
        const float r = std::sqrt((-2.0f * kLn2) * fastLog2(1.0f - u1));
        return r * fastCos(u2);
    }
};

/// PCG-XSH-RR 64/32 (O'Neill), reference constants. A sequential generator for exactly one
/// owner; every member is constexpr, noexcept and allocation-free, so it may live and advance
/// on the audio thread. Streams differ in their increment; the same seed with different
/// streams gives unrelated sequences. Frozen format (see the header comment).
class Pcg32 {
public:
    /// Seeds the generator exactly like the reference pcg32_srandom_r: inc = (stream << 1) | 1,
    /// state = 0, step, state += seed, step.
    constexpr Pcg32(std::uint64_t seed, std::uint64_t stream) noexcept : inc_((stream << 1) | 1u)
    {
        step();
        state_ += seed;
        step();
    }

    /// Next 32-bit output.
    [[nodiscard]] constexpr std::uint32_t next() noexcept
    {
        const std::uint64_t old = state_;
        step();
        const auto xorShifted = static_cast<std::uint32_t>(((old >> 18) ^ old) >> 27);
        const auto rotation = static_cast<int>(old >> 59);
        return std::rotr(xorShifted, rotation);
    }

    /// Uniform in [0, 1): the top 24 bits of next() times 2^-24 (exact multiples, never 1).
    [[nodiscard]] constexpr float unit() noexcept
    {
        return static_cast<float>(next() >> 8) * 0x1p-24f;
    }

    /// Advances the generator by `steps` outputs in O(log steps) (Brown's LCG stride algorithm
    /// in wrapping 64-bit arithmetic): jump(n) followed by next() equals n + 1 calls of next().
    /// The period is 2^64, so jump(2^64 - n) undoes jump(n).
    constexpr void jump(std::uint64_t steps) noexcept
    {
        std::uint64_t accMultiplier = 1;
        std::uint64_t accIncrement = 0;
        std::uint64_t curMultiplier = kMultiplier;
        std::uint64_t curIncrement = inc_;
        while (steps != 0) {
            if ((steps & 1u) != 0) {
                accMultiplier *= curMultiplier;
                accIncrement = accIncrement * curMultiplier + curIncrement;
            }
            curIncrement = (curMultiplier + 1u) * curIncrement;
            curMultiplier *= curMultiplier;
            steps >>= 1;
        }
        state_ = accMultiplier * state_ + accIncrement;
    }

    /// Internal LCG state, for tests and for persisting a generator position.
    [[nodiscard]] constexpr std::uint64_t state() const noexcept { return state_; }
    /// The stream's (odd) increment.
    [[nodiscard]] constexpr std::uint64_t increment() const noexcept { return inc_; }

private:
    static constexpr std::uint64_t kMultiplier = 6364136223846793005ull;

    constexpr void step() noexcept { state_ = state_ * kMultiplier + inc_; }

    std::uint64_t state_ = 0;
    std::uint64_t inc_;
};

}  // namespace keel::dsp
