#pragma once

// Interpolation policies used as template parameters (or plain members) in hot loops:
// sample readers, delay lines, grain renderers. Every policy is an *instance*: Linear and
// Hermite4 are empty, constexpr default-constructible structs; Sinc8 and Sinc16 hold a pointer
// to a SincTable that the owner built off the audio thread. Renderers call `interp.read(...)`
// on a member, so switching policy never changes a call site and nothing global or lazily
// initialised is involved (document 04 forbids magic statics on the audio path).
//
// Tap placement for N taps, with i = floor(pos) and frac = pos - i in [0, 1):
//
//     Linear   (N = 2)   taps i     .. i + 1    TapsBefore 0, TapsAfter 1, GuardFrames 1
//     Hermite4 (N = 4)   taps i - 1 .. i + 2    TapsBefore 1, TapsAfter 2, GuardFrames 2
//     Sinc8    (N = 8)   taps i - 3 .. i + 4    TapsBefore 3, TapsAfter 4, GuardFrames 4
//     Sinc16   (N = 16)  taps i - 7 .. i + 8    TapsBefore 7, TapsAfter 8, GuardFrames 8
//
// A buffer read with read() must be valid on [i - TapsBefore, i + TapsAfter] for every position
// the caller produces. Reverse playback reads the same taps, so guard regions are symmetric:
// both ends need GuardFrames frames, and kMaxGuardFrames is the framework-wide minimum that
// sample loaders pad with regardless of the engine's eventual policy.
//
// Preconditions common to every read: `pos` is finite (asserted in debug only; the scheduler
// that produces positions is responsible for finiteness) and |pos| < 2^62 (fastFloor). The
// fraction is always formed in double (`pos - double(i)`) and cast once, so positions beyond
// 2^24 frames keep their precision. Measured error tables are in sinc_table.hpp, with what they
// do and do not bound: no policy band-limits a read faster than 1x (an increment above 1).
//
// All read functions are real-time safe: noexcept, allocation-free, fixed loop bounds.

#include <keel/base/assert.hpp>
#include <keel/dsp/math.hpp>
#include <keel/dsp/sinc_table.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace keel::dsp::interp {

/// Largest GuardFrames of any shipped policy (Sinc16). Sample loaders pad both ends with at
/// least this many frames so any engine configuration can read the sample safely.
inline constexpr int kMaxGuardFrames = 8;

namespace detail {

/// Ring index of tap `k` (0-based within the kernel) for a read whose floor index is `index`.
/// The arithmetic is unsigned and modular: 2^64 is a multiple of every power-of-two capacity,
/// so negative and huge indices wrap correctly without any branch.
[[nodiscard]] constexpr std::size_t ringIndex(std::int64_t index, int tapsBefore, int k,
                                              std::uint32_t mask) noexcept
{
    const std::uint64_t base = static_cast<std::uint64_t>(index) - static_cast<std::uint64_t>(tapsBefore);
    return static_cast<std::size_t>((base + static_cast<std::uint64_t>(k)) & static_cast<std::uint64_t>(mask));
}

}  // namespace detail

/// Two-point linear interpolation. Cheapest and least accurate (sinc_table.hpp's error table).
/// Halfway between two frames it returns their average, which scales a tone at frequency f by
/// cos(pi f / sampleRate): a droop, not an image, and one that grows toward the Nyquist. Integer
/// positions reproduce the sample bit-exactly, including signed zero. Exact fraction 1 returns
/// the next sample. Extreme finite opposite-sign taps use widened weighted arithmetic for valid
/// interior fractions, avoiding an overflowing float difference. Ordinary interior arithmetic
/// is unchanged; this does not sanitize nonfinite samples or invalid fractions.
struct Linear {
    static constexpr int Taps = 2;
    static constexpr int TapsBefore = 0;
    static constexpr int TapsAfter = 1;
    static constexpr int GuardFrames = 1;

    constexpr Linear() noexcept = default;

    /// Reads at fractional position `pos`; `data` must be valid on [floor(pos), floor(pos) + 1].
    [[nodiscard]] float read(const float* data, double pos) const noexcept KEEL_RT
    {
        KEEL_EXPECT(std::isfinite(pos));
        const std::int64_t i = fastFloor(pos);
        const float frac = static_cast<float>(pos - static_cast<double>(i));
        const float* x = data + i;
        return blend(x[0], x[1], frac);
    }

    /// Ring read: integer index (any value, modular) plus float fraction in [0, 1].
    /// `mask` = capacity - 1 for a power-of-two capacity >= Taps.
    [[nodiscard]] float readWrapped(const float* data, std::uint32_t mask, std::int64_t index,
                                    float frac) const noexcept KEEL_RT
    {
        const float y0 = data[detail::ringIndex(index, TapsBefore, 0, mask)];
        const float y1 = data[detail::ringIndex(index, TapsBefore, 1, mask)];
        return blend(y0, y1, frac);
    }

    /// Ring read at an absolute double position (split into floor and fraction here).
    [[nodiscard]] float readWrapped(const float* data, std::uint32_t mask, double pos) const noexcept KEEL_RT
    {
        KEEL_EXPECT(std::isfinite(pos));
        const std::int64_t i = fastFloor(pos);
        return readWrapped(data, mask, i, static_cast<float>(pos - static_cast<double>(i)));
    }

private:
    [[nodiscard]] static float blend(float y0, float y1, float frac) noexcept KEEL_RT
    {
        if (frac == 0.0f) {
            return y0;
        }
        if (frac == 1.0f) {
            return y1;
        }
        // No widened arithmetic on the ordinary audio path. A float delta can overflow only
        // between opposite signs with at least one magnitude above this conservative boundary.
        constexpr float halfMax = 0.5f * std::numeric_limits<float>::max();
        if (frac > 0.0f && frac < 1.0f && ((y0 < 0.0f && y1 > 0.0f) || (y0 > 0.0f && y1 < 0.0f)) &&
            (std::fabs(y0) > halfMax || std::fabs(y1) > halfMax) && std::isfinite(y0) && std::isfinite(y1)) {
            const double f = static_cast<double>(frac);
            return static_cast<float>((1.0 - f) * static_cast<double>(y0) + f * static_cast<double>(y1));
        }
        return y0 + frac * (y1 - y0);
    }
};

/// Four-point, third-order Hermite (Catmull-Rom) interpolation. frac == 0 returns the centre
/// sample bit-exactly (c0 = y1).
struct Hermite4 {
    static constexpr int Taps = 4;
    static constexpr int TapsBefore = 1;
    static constexpr int TapsAfter = 2;
    static constexpr int GuardFrames = 2;

    constexpr Hermite4() noexcept = default;

    /// Reads at fractional position `pos`; `data` must be valid on [floor(pos) - 1, floor(pos) + 2].
    [[nodiscard]] float read(const float* data, double pos) const noexcept
    {
        KEEL_EXPECT(std::isfinite(pos));
        const std::int64_t i = fastFloor(pos);
        const float frac = static_cast<float>(pos - static_cast<double>(i));
        const float* x = data + (i - 1);
        return evaluate(x[0], x[1], x[2], x[3], frac);
    }

    [[nodiscard]] float readWrapped(const float* data, std::uint32_t mask, std::int64_t index,
                                    float frac) const noexcept
    {
        return evaluate(data[detail::ringIndex(index, TapsBefore, 0, mask)],
                        data[detail::ringIndex(index, TapsBefore, 1, mask)],
                        data[detail::ringIndex(index, TapsBefore, 2, mask)],
                        data[detail::ringIndex(index, TapsBefore, 3, mask)], frac);
    }

    [[nodiscard]] float readWrapped(const float* data, std::uint32_t mask, double pos) const noexcept
    {
        KEEL_EXPECT(std::isfinite(pos));
        const std::int64_t i = fastFloor(pos);
        return readWrapped(data, mask, i, static_cast<float>(pos - static_cast<double>(i)));
    }

    /// The Catmull-Rom polynomial on samples y0..y3 (y1 at the integer position).
    [[nodiscard]] static constexpr float evaluate(float y0, float y1, float y2, float y3, float frac) noexcept
    {
        const float c0 = y1;
        const float c1 = 0.5f * (y2 - y0);
        const float c2 = y0 - 2.5f * y1 + 2.0f * y2 - 0.5f * y3;
        const float c3 = 0.5f * (y3 - y0) + 1.5f * (y1 - y2);
        return ((c3 * frac + c2) * frac + c1) * frac + c0;
    }
};

/// Table-driven windowed-sinc interpolation with N taps: two kernel rows are dotted with the
/// N samples around the position and blended linearly by the residual phase. Row 0 is the exact
/// delta, so integer positions reproduce the sample bit-exactly.
///
/// Holds a non-owning pointer to a SincTable with `taps() == N`; the table must outlive every
/// reader and is immutable, so a policy instance may be copied freely (including into pools).
template <int N>
class SincPolicy {
public:
    static_assert(N >= 2 && (N % 2) == 0, "sinc policies need an even tap count");
    static constexpr int Taps = N;
    static constexpr int TapsBefore = N / 2 - 1;
    static constexpr int TapsAfter = N / 2;
    static constexpr int GuardFrames = N / 2;

    /// Precondition: table.taps() == N. The table is referenced, not copied.
    explicit SincPolicy(const SincTable& table) noexcept : table_(&table) { KEEL_ASSERT(table.taps() == N); }

    [[nodiscard]] const SincTable& table() const noexcept { return *table_; }

    /// Reads at fractional position `pos`; `data` must be valid on
    /// [floor(pos) - TapsBefore, floor(pos) + TapsAfter].
    [[nodiscard]] float read(const float* data, double pos) const noexcept
    {
        KEEL_EXPECT(std::isfinite(pos));
        const std::int64_t i = fastFloor(pos);
        const double fracD = pos - static_cast<double>(i);
        // fracD <= 1 - 2^-53, so fracD * R rounds to at most R - 2^-44 for power-of-two R and
        // never past R for any R; rows R and R + 1 exist regardless.
        const double pf = fracD * static_cast<double>(table_->oversample());
        const int p = static_cast<int>(pf);
        KEEL_EXPECT(p >= 0 && p <= table_->oversample());
        const float tf = static_cast<float>(pf - static_cast<double>(p));
        const float* x = data + (i - TapsBefore);
        return blend(table_->row(p), x, tf);
    }

    /// Ring read: integer index (modular) plus float fraction in [0, 1]. A fraction that rounded
    /// to exactly 1.0f selects row R with residual 0, which row R + 1 makes addressable.
    [[nodiscard]] float readWrapped(const float* data, std::uint32_t mask, std::int64_t index,
                                    float frac) const noexcept
    {
        const double pf = static_cast<double>(frac) * static_cast<double>(table_->oversample());
        const int p = static_cast<int>(pf);
        KEEL_EXPECT(p >= 0 && p <= table_->oversample());
        const float tf = static_cast<float>(pf - static_cast<double>(p));
        const float* r0 = table_->row(p);
        const float* r1 = r0 + N;
        float a0 = 0.0f;
        float a1 = 0.0f;
        for (int k = 0; k < N; ++k) {
            const float s = data[detail::ringIndex(index, TapsBefore, k, mask)];
            a0 += r0[static_cast<std::size_t>(k)] * s;
            a1 += r1[static_cast<std::size_t>(k)] * s;
        }
        return a0 + tf * (a1 - a0);
    }

    [[nodiscard]] float readWrapped(const float* data, std::uint32_t mask, double pos) const noexcept
    {
        KEEL_EXPECT(std::isfinite(pos));
        const std::int64_t i = fastFloor(pos);
        return readWrapped(data, mask, i, static_cast<float>(pos - static_cast<double>(i)));
    }

private:
    /// Two dot products (rows r0 and r0 + N against x[0..N)), accumulated in ascending k, then
    /// blended by tf. tf == 0 with row 0 returns x[TapsBefore] bit-exactly.
    [[nodiscard]] static float blend(const float* r0, const float* x, float tf) noexcept
    {
        const float* r1 = r0 + N;
        float a0 = 0.0f;
        float a1 = 0.0f;
        for (int k = 0; k < N; ++k) {
            const std::size_t j = static_cast<std::size_t>(k);
            a0 += r0[j] * x[j];
            a1 += r1[j] * x[j];
        }
        return a0 + tf * (a1 - a0);
    }

    const SincTable* table_;
};

/// 8-tap windowed sinc (Kaiser beta 5.5 by default). Better than Hermite4 above ~0.1 Nyquist.
using Sinc8 = SincPolicy<8>;
/// 16-tap windowed sinc (Kaiser beta 8.5 by default). Lowest error at every frequency.
using Sinc16 = SincPolicy<16>;

static_assert(Sinc16::GuardFrames == kMaxGuardFrames, "kMaxGuardFrames must track the widest policy");

}  // namespace keel::dsp::interp
