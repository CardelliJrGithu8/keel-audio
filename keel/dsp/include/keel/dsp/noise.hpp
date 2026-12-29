#pragma once

#include <keel/base/platform.hpp>
#include <keel/dsp/rng.hpp>

#include <cstdint>

// Noise as a pure function of the absolute sample position (docs/ARCHITECTURE.md §16, determinism):
// the value at position p of stream s under seed k is Rng::bipolar(Rng::derive(k, s, p, purpose)),
// uniform in [-1, 1). Two generators at the same position agree, a render is bit-identical for
// every block plan, and no state is shared between voices or threads.
//
// Realtime-safe: no allocation, no locks, no libm.

namespace keel::dsp {

class WhiteNoise {
public:
    static constexpr std::uint32_t kPurpose = 0x4E4F4953u; // "NOIS"

    WhiteNoise() noexcept = default;
    WhiteNoise(std::uint64_t seed, std::uint32_t stream) noexcept : seed_(seed), stream_(stream) {}

    void configure(std::uint64_t seed, std::uint32_t stream) noexcept {
        seed_ = seed;
        stream_ = stream;
    }

    /// The sample at an absolute position, without touching the generator's own position.
    [[nodiscard]] float at(std::int64_t position) const noexcept {
        return Rng::bipolar(Rng::derive(seed_, stream_, static_cast<std::uint64_t>(position), kPurpose));
    }

    /// Sets the position the next tick() reads (the absolute frame of the next sample).
    void seek(std::int64_t position) noexcept { position_ = position; }
    [[nodiscard]] std::int64_t position() const noexcept { return position_; }

    /// The sample at the current position, then advances.
    [[nodiscard]] float tick() noexcept { return at(position_++); }

    void process(float* out, std::uint32_t frames) noexcept {
        for (std::uint32_t i = 0; i < frames; ++i) {
            out[i] = tick();
        }
    }

    [[nodiscard]] std::uint64_t seed() const noexcept { return seed_; }
    [[nodiscard]] std::uint32_t stream() const noexcept { return stream_; }

private:
    std::uint64_t seed_ = 1;
    std::uint32_t stream_ = 0;
    std::int64_t position_ = 0;
};

} // namespace keel::dsp
