#pragma once

// Numeric foundations shared by every util component. Everything here is constexpr or
// inline, allocation-free and real-time safe. Fast approximations (fastSin, fastPow2, ...)
// carry documented error bounds that the util tests measure against double libm references;
// the bounds below are the contract, the measured values are quoted for information.
//
// Determinism: none of the fast* functions calls a transcendental libm routine, so their
// results depend only on IEEE float arithmetic (and, between builds, on contraction; see
// docs/architecture/04, determinism rule 7). std::floor / std::sqrt / std::fabs are exact
// everywhere and are the only <cmath> functions used.

#include <keel/rt/denormals.hpp>

#include <bit>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>

namespace keel::dsp {

inline constexpr float kPi = std::numbers::pi_v<float>;
inline constexpr float kTwoPi = 2.0f * std::numbers::pi_v<float>;
inline constexpr double kPiD = std::numbers::pi;
inline constexpr double kTwoPiD = 2.0 * std::numbers::pi;

/// ln 2 and log2 e in float, for converting between natural and binary exponentials.
inline constexpr float kLn2 = std::numbers::ln2_v<float>;
inline constexpr float kLog2E = std::numbers::log2e_v<float>;

/// Largest integer <= x, exact for negative inputs, no libm call. Precondition: x is finite and
/// |x| < 2^62. The branch compiles to a conditional move.
[[nodiscard]] constexpr std::int64_t fastFloor(double x) noexcept
{
    const auto i = static_cast<std::int64_t>(x);
    return i - ((static_cast<double>(i) > x) ? 1 : 0);
}

template <class T>
[[nodiscard]] constexpr T clamp(T value, T low, T high) noexcept
{
    return value < low ? low : (value > high ? high : value);
}

template <class T>
[[nodiscard]] constexpr T lerp(T a, T b, T t) noexcept
{
    return a + (b - a) * t;
}

/// Fractional part of a phase expressed in turns: x - floor(x), always in [0, 1). Any role,
/// no allocation, no libm transcendental (std::floor is exact). Precondition: x is finite.
/// The single value that float rounding can push to exactly 1.0f (tiny negative inputs) is
/// wrapped to 0.0f, so table indices derived from the result never overrun.
[[nodiscard]] inline float wrap01(float x) noexcept
{
    const float r = x - std::floor(x);
    return (r < 1.0f) ? r : 0.0f;
}

// ------------------------------------------------------------------------------------------------
// Fast approximations. All are real-time safe (any role, no allocation, no locks), branch-free
// apart from conditional moves, and clamp their inputs so that every finite input yields a
// finite output. NaN inputs are not finite: the clamped functions map NaN to their lower clamp
// (an unspecified finite value); fastSin/fastCos/wrap01 propagate NaN.
// ------------------------------------------------------------------------------------------------

namespace detail {

// Degree-9 odd minimax polynomial for sin(2 pi t) on t in [-0.25, 0.25] (fit error 3.3e-9 in
// double; float evaluation dominates the measured error).
inline constexpr float kSinC1 = 6.2831851601e+00f;
inline constexpr float kSinC3 = -4.1341655033e+01f;
inline constexpr float kSinC5 = 8.1601004173e+01f;
inline constexpr float kSinC7 = -7.6549784263e+01f;
inline constexpr float kSinC9 = 3.9536719310e+01f;

// Degree-5 minimax polynomial for 2^f on f in [0, 1) with the constant term forced to exactly 1
// (fit error 8.2e-8 relative in double).
inline constexpr float kPow2C1 = 6.9315131194e-01f;
inline constexpr float kPow2C2 = 2.4016444914e-01f;
inline constexpr float kPow2C3 = 5.5799915609e-02f;
inline constexpr float kPow2C4 = 9.0170277846e-03f;
inline constexpr float kPow2C5 = 1.8671309802e-03f;

// 2 / ln 2, scale of the atanh series log2(m) = (2/ln2) * (u + u^3/3 + u^5/5 + u^7/7),
// u = (m - 1)/(m + 1).
inline constexpr float kTwoOverLn2 = 2.8853900818f;
inline constexpr float kSqrt2 = std::numbers::sqrt2_v<float>;

// probit (the inverse normal CDF). The function is odd about p = 0.5, so the central branch is
// q * R(q^2) with q = p - 0.5, and the tails are governed by t = sqrt(-2 ln r) for the smaller
// tail mass r, where the exact function behaves as t minus a correction smooth in 1/t. The
// structure is standard; these coefficients were fitted here against a double-precision reference
// (fit error 5.8e-8 for the central branch and 2.8e-10 for the tail, both in double, so float
// evaluation and fastLog2 dominate the measured error).
inline constexpr float kProbitSplit = 0.075f;  // tail mass below which the tail branch is used

inline constexpr float kProbitCentralN0 = 2.506628407e+00f;
inline constexpr float kProbitCentralN1 = -1.583417819e+01f;
inline constexpr float kProbitCentralN2 = 2.670030893e+01f;
inline constexpr float kProbitCentralN3 = -8.292125280e+00f;
inline constexpr float kProbitCentralD1 = -7.364104666e+00f;
inline constexpr float kProbitCentralD2 = 1.605981147e+01f;
inline constexpr float kProbitCentralD3 = -9.401611888e+00f;

inline constexpr float kProbitTailN0 = 1.661868391e-02f;
inline constexpr float kProbitTailN1 = 4.915967670e+00f;
inline constexpr float kProbitTailN2 = 4.934510964e+01f;
inline constexpr float kProbitTailN3 = 7.333900267e+01f;
inline constexpr float kProbitTailN4 = 3.717511979e+00f;
inline constexpr float kProbitTailD1 = 1.747083643e+01f;
inline constexpr float kProbitTailD2 = 5.278010135e+01f;
inline constexpr float kProbitTailD3 = 3.212575186e+01f;

/// sin(2 pi t) for a residual t in [-0.5, 0.5] (a few ulps beyond through rounding are fine):
/// folds onto [-0.25, 0.25] with sin(2 pi t) = sin(2 pi (0.5 - t)) = sin(2 pi (-0.5 - t)) and
/// evaluates the odd polynomial.
[[nodiscard]] constexpr float sinOfResidual(float t) noexcept
{
    t = (t > 0.25f) ? 0.5f - t : ((t < -0.25f) ? -0.5f - t : t);
    const float s = t * t;
    return t * (kSinC1 + s * (kSinC3 + s * (kSinC5 + s * (kSinC7 + s * kSinC9))));
}

}  // namespace detail

/// Sine of a phase given in turns (1.0 = one full cycle, i.e. sin(2 pi turns)).
/// Contract: |fastSin(x) - sin(2 pi x)| <= 1e-5 for every finite x (measured 2.1e-7; the
/// residual is float rounding of the polynomial). The phase is wrapped in float with
/// std::floor, never through an integer, so any finite magnitude is safe and the accuracy does
/// not degrade with magnitude; inputs beyond 2^23 are integers in float and return 0. Exactly
/// 0 at integer turns. Not constexpr because std::floor is not constexpr in C++20.
[[nodiscard]] inline float fastSin(float turns) noexcept
{
    // Residual to the nearest integer, in [-0.5, 0.5] (the endpoints only through rounding);
    // the subtraction is exact.
    return detail::sinOfResidual(turns - std::floor(turns + 0.5f));
}

/// Cosine of a phase in turns, cos(2 pi turns) = sin(2 pi (turns + 0.25)). Same bound as
/// fastSin (1e-5, measured 3.3e-7) for every finite magnitude: the quarter turn is added to the
/// wrapped residual, not to the raw phase, so large phases lose nothing to the rounding of
/// `turns + 0.25f` (which alone would cost 1e-4 at 1000 turns). Agrees with
/// fastSin(turns + 0.25f) bit-exactly for turns in [-0.25, 0.25]; beyond that the two diverge
/// slowly (measured 3.9e-7 at |turns| <= 1, 3.0e-6 at |turns| <= 8) because fastSin rounds the
/// shifted phase before wrapping it. The divergence is fastSin's rounding, not an error in
/// fastCos, which is the more accurate of the two; both stay inside the 1e-5 contract.
[[nodiscard]] inline float fastCos(float turns) noexcept
{
    // n = round(turns + 0.25), residual (turns - n) is exact, then shift by the quarter turn.
    return detail::sinOfResidual((turns - std::floor(turns + 0.75f)) + 0.25f);
}

/// 2^x for x clamped to [-126, 127] (so the result is always a normal, finite float in
/// [2^-126, 2^127 * (2 - 2^-23)]). Contract: relative error <= 5e-7 (measured 1.8e-7).
/// Integer inputs are exact (the fraction polynomial's constant term is exactly 1 and the
/// integer part is injected into the exponent field with std::bit_cast). constexpr-evaluable.
[[nodiscard]] constexpr float fastPow2(float x) noexcept
{
    // NaN-safe clamp: NaN fails both comparisons and lands on the lower bound.
    const float lo = (x > -126.0f) ? x : -126.0f;
    const float xc = (lo < 127.0f) ? lo : 127.0f;
    int i = static_cast<int>(xc);                 // truncation toward zero, safe after the clamp
    i -= (static_cast<float>(i) > xc) ? 1 : 0;    // floor
    const float f = xc - static_cast<float>(i);   // [0, 1), exact (Sterbenz)
    const float p = 1.0f + f * (detail::kPow2C1 +
                                f * (detail::kPow2C2 +
                                     f * (detail::kPow2C3 + f * (detail::kPow2C4 + f * detail::kPow2C5))));
    // Add i to the exponent field; the conversion of a negative i to uint32 is modular and the
    // subsequent overflow of the addition is well defined for unsigned arithmetic.
    return std::bit_cast<float>(std::bit_cast<std::uint32_t>(p) + (static_cast<std::uint32_t>(i) << 23));
}

/// e^x for x clamped to [-87.3, 88.0] (results in about [1.2e-38, 1.65e38], finite).
/// Contract: relative error <= 1e-6 for |x| <= 10 and <= 1e-5 over the whole clamp range
/// (measured 6e-7 and 3.9e-6): fastPow2's bound plus the float rounding of the exponent
/// x * log2 e, which grows as |x| * 6e-8. fastExp(0) == 1 exactly. constexpr-evaluable.
[[nodiscard]] constexpr float fastExp(float x) noexcept
{
    const float lo = (x > -87.3f) ? x : -87.3f;
    const float xc = (lo < 88.0f) ? lo : 88.0f;
    return fastPow2(xc * kLog2E);
}

/// log2(x) for x clamped to [FLT_MIN, FLT_MAX]: zero, negatives and denormals give exactly
/// -126, +inf gives log2(FLT_MAX) ~ 128, NaN gives -126. Callers pass finite positive values;
/// the clamps only guarantee finiteness. Contract: |error| <= 5e-7 * max(1, |log2 x|), i.e.
/// 5e-7 absolute for x in [0.5, 2] and 5e-7 relative to the result beyond (a float near 100
/// cannot resolve better than 4e-6; the series itself contributes 4e-8). Measured 1.7e-7
/// absolute on [1/16, 16]. Exact for every power of two in [2^-126, 2^127]. constexpr-evaluable.
[[nodiscard]] constexpr float fastLog2(float x) noexcept
{
    constexpr float kMin = std::numeric_limits<float>::min();
    constexpr float kMax = std::numeric_limits<float>::max();
    const float lo = (x > kMin) ? x : kMin;
    const float xc = (lo < kMax) ? lo : kMax;
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(xc);
    int e = static_cast<int>((bits >> 23) & 0xFFu) - 127;
    float m = std::bit_cast<float>((bits & 0x7FFFFFu) | 0x3F800000u);  // [1, 2)
    if (m > detail::kSqrt2) {  // move the mantissa to [sqrt(1/2), sqrt 2) so |u| <= 0.1716
        m *= 0.5f;
        ++e;
    }
    const float u = (m - 1.0f) / (m + 1.0f);
    const float u2 = u * u;
    return static_cast<float>(e) +
           detail::kTwoOverLn2 * u * (1.0f + u2 * ((1.0f / 3.0f) + u2 * ((1.0f / 5.0f) + u2 * (1.0f / 7.0f))));
}

/// tanh(x) by the Pade [7/6] rational approximation with x clamped to [-4.97, 4.97].
/// Contract: absolute error <= 1.5e-4 (measured 9.6e-5, at the clamp). Exactly odd
/// (fastTanh(-x) == -fastTanh(x) bit for bit), fastTanh(0) == 0, |result| <= 1 for all inputs.
/// constexpr-evaluable.
[[nodiscard]] constexpr float fastTanh(float x) noexcept
{
    const float lo = (x > -4.97f) ? x : -4.97f;
    const float xc = (lo < 4.97f) ? lo : 4.97f;
    const float s = xc * xc;
    const float num = xc * (135135.0f + s * (17325.0f + s * (378.0f + s)));
    const float den = 135135.0f + s * (62370.0f + s * (3150.0f + s * 28.0f));
    return num / den;
}

/// probit(p): the inverse normal CDF, the value x for which a standard normal lies below x with
/// probability p. p is clamped to [1e-7, 1 - 1e-7], so every finite input gives a finite result in
/// about [-5.2, 5.2] and NaN maps to the lower clamp.
///
/// Wanted for placing N things at the quantiles of a normal rather than sampling from one:
/// probit((i + 0.5) / N) gives N positions, ordered and symmetric, which is what a detune spread, a
/// grain scatter, a stereo spread or noise-shaped dither needs. rt::Rng::gaussian is the other
/// thing - it draws deviates - and cannot be used for this.
///
/// Contract: absolute error <= 1e-4 over the whole clamped range (measured 2.4e-6 on a uniform
/// sweep and 1.9e-6 through both tails; the rational fits contribute 6e-8, so what is left is float
/// evaluation), and the result is non-decreasing for inputs at least 1e-6 apart in p. The first
/// consumer, High Wired Nerves' Gaussian detune, measured it again from its side (2026-09-18):
/// 2.1e-7 over its sixteen quantiles against a double-precision reference, ordering and oddness
/// bit for bit, and the bound it had asked for, 1e-4, comes to 1.4e-5 cents at its widest spread -
/// a hundred times tighter than a listener resolves. A bound is sized in the unit the listener
/// hears; this one was sized by judgement and happens to be generous both ways.
///
/// Not for closer inputs than that, which is the honest limit rather than a caveat: the exact
/// function's slope is never below sqrt(2 pi) = 2.5066, so its values separate faster than its
/// arguments and it is strictly increasing - but this approximation's rounding does not, and
/// adjacent floats can come back out of order by about one ulp. Measured by walking adjacent
/// floats: none out of order around 0.5, 0.75, 0.05, 0.95 or 0.001, and 4615 in 200000 steps
/// around 0.25, worst inversion 6e-8. Sweeping the domain at a fixed step, 1e-7 gives 63500
/// inversions, 3e-7 gives one, and 1e-6 and coarser give none. A caller taking N quantiles is far
/// inside that: even N = 100000 spaces its arguments 1e-5 apart.
///
/// Exactly odd about one half: probit(0.5) is exactly 0, and probit(1 - p)
/// == -probit(p) bit for bit wherever 1 - p is exact in float, because the two are computed from
/// the same branch on the same tail mass and only the sign differs. Determinism: no libm
/// transcendental (std::sqrt is exact, the logarithm comes from fastLog2), so a saved patch places
/// its voices identically on every platform - which is the reason this exists rather than a call
/// to a library's erfinv. Not constexpr: std::sqrt is not, before C++26.
[[nodiscard]] inline float probit(float p) noexcept
{
    constexpr float kEdge = 1.0e-7f;
    const float lo = (p > kEdge) ? p : kEdge;
    const float pc = (lo < 1.0f - kEdge) ? lo : 1.0f - kEdge;

    // Work on the smaller tail mass and put the sign back at the end: the two halves then differ
    // only in sign, and the central branch sees q = 0 exactly at p = 0.5.
    //
    // The subtraction is done in double and rounded once. In float it cancels: at p = 0.99998 the
    // tail mass is 2e-5, so a float's 6e-8 of absolute room in p becomes 3e-3 of relative error in
    // r, and probit magnifies that by 1/(r t) - measured 3.1e-4 of error, three times the contract,
    // before this was changed. None of that was inherent to a float argument: the exact tail mass
    // of the float that was passed is representable, and this recovers it.
    const bool upper = pc > 0.5f;
    const float r = upper ? static_cast<float>(1.0 - static_cast<double>(pc)) : pc;
    const float sign = upper ? 1.0f : -1.0f;

    float magnitude = 0.0f;
    if (r >= detail::kProbitSplit) {
        // Central: odd in q about the midpoint, so a rational in q^2 carries the whole branch.
        const float q = 0.5f - r;  // >= 0, and exactly 0 at p == 0.5
        const float u = q * q;
        const float num = detail::kProbitCentralN0 +
                          u * (detail::kProbitCentralN1 + u * (detail::kProbitCentralN2 + u * detail::kProbitCentralN3));
        const float den = 1.0f + u * (detail::kProbitCentralD1 + u * (detail::kProbitCentralD2 + u * detail::kProbitCentralD3));
        magnitude = q * (num / den);
    } else {
        // Tail: t = sqrt(-2 ln r) grows like the answer, and what is left is smooth in 1/t.
        const float t = std::sqrt(-2.0f * kLn2 * fastLog2(r));
        const float v = 1.0f / t;
        const float num = detail::kProbitTailN0 +
                          v * (detail::kProbitTailN1 +
                               v * (detail::kProbitTailN2 + v * (detail::kProbitTailN3 + v * detail::kProbitTailN4)));
        const float den = 1.0f + v * (detail::kProbitTailD1 + v * (detail::kProbitTailD2 + v * detail::kProbitTailD3));
        magnitude = t - (num / den);
    }
    // Adding zero is a no-op except that it turns the -0 the lower branch would give at p == 0.5
    // into +0, so the midpoint is the same zero whichever side it is approached from.
    return sign * magnitude + 0.0f;
}

// ------------------------------------------------------------------------------------------------
// Denormal hygiene (docs/architecture/04, numerical hygiene). Modules must not rely on the
// adapter's FTZ/DAZ; recursive filters add kAntiDenormal to their input and states can be
// flushed explicitly.
// ------------------------------------------------------------------------------------------------

/// Tiny DC offset (1e-15, -300 dB) added to the *input* of recursive filters so their state
/// never decays into the denormal range. Removed by any high-pass; inaudible otherwise.
inline constexpr float kAntiDenormal = 1.0e-15f;

/// Returns 0 for denormal (and zero) inputs, x otherwise. NaN and infinities pass through.
/// Pure bit arithmetic: constexpr, any role, no libm.
[[nodiscard]] constexpr float flushDenormal(float x) noexcept
{
    const std::uint32_t magnitude = std::bit_cast<std::uint32_t>(x) & 0x7FFFFFFFu;
    return (magnitude < 0x00800000u) ? 0.0f : x;
}

/// Flush-to-zero / denormals-are-zero scope: provided by rt::DenormalGuard (docs/REALTIME_SAFETY.md RS-9).
using ScopedFlushDenormals = keel::rt::DenormalGuard;

}  // namespace keel::dsp
