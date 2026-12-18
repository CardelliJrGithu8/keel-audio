#include <keel/dsp/rng.hpp>

// Everything in rng.hpp is constexpr or inline. This translation unit pins the persisted hash
// format at library build time: if any of these fails, presets and projects saved by earlier
// builds would sound different, and nothing records which format they were saved with (see
// rng.hpp).

namespace keel::dsp {

static_assert(Rng::derive(0, 0, 0, 0) == 0x2CE809AE01CAB7D7ull, "Rng::derive is a persisted format");
static_assert(Rng::derive(1, 0, 0, 0) == 0x1EB51E50DC56952Aull, "Rng::derive is a persisted format");
static_assert(Rng::derive(0, 1, 0, 0) == 0x71BB814121CEFD66ull, "Rng::derive is a persisted format");
static_assert(Rng::derive(0, 0, 1, 0) == 0x26604C9094E1C653ull, "Rng::derive is a persisted format");
static_assert(Rng::derive(0, 0, 0, 1) == 0x6AD5FF626BAC2349ull, "Rng::derive is a persisted format");
static_assert(Rng::derive(0x123456789ABCDEF0ull, 7, 123456789, 3) == 0xC870AA3A10155023ull,
              "Rng::derive is a persisted format");
static_assert(Rng::derive(0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFu, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFu) ==
                  0x33E147F5C8656801ull,
              "Rng::derive is a persisted format");
static_assert(hashCombine(1, 2) == 0x72FDC7F1D738255Cull, "hashCombine is a persisted format");
static_assert(mix64(0) == 0, "mix64 is the Stafford-13 finaliser; derive must never feed it 0");

/// The randomness format's version; nothing persists it (rng.hpp). Bump together with any change
/// to the hash chain or the value mappings.
[[nodiscard]] std::uint32_t rngFormatVersion() noexcept
{
    return 1u;
}

}  // namespace keel::dsp
