#pragma once

// Normalized <-> plain value mapping (docs/architecture/07-interfaces-param-state.md, Part A).
//
// The host/UI currency is the NORMALIZED value in [0, 1]; the audio currency is the PLAIN value
// in DSP units. A Mapping is the pure function between them: it holds no state, reads no global
// state, and depends only on its own fields, so the same Mapping gives the same answer on any
// thread at any time.
//
// THREAD ROLE. `toPlain`, `toNormalized` and `snap` are called once per parameter per control
// tick from the audio thread. Every function here is noexcept, allocation free, lock free and
// branch bounded. Cost: Linear, Discrete, Bool and Enum are arithmetic only; Log costs one
// std::log2 plus one std::exp2 and Skew one std::pow (libm, no allocation, no locks). Both are
// per tick, never per sample - document 04's performance rule forbids a transcendental per
// sample, not per tick.
//
// TOTALITY. Every function is total. Inputs are clamped, degenerate configurations (min == max,
// steps <= 1, skew <= 0, Log with a non-positive endpoint, non-finite fields) are given a
// defined finite answer, and NO FINITE OR NON-FINITE INPUT CAN PRODUCE NaN OR INFINITY. What a
// degenerate configuration does is spelled out per member below; `isValid()` reports whether the
// mapping is well formed, and `Table::Builder` refuses a descriptor whose mapping is not.
//
// CONVENTIONS, in one place:
//
//   Linear    plain = min + (max - min) * n
//   Log       plain = min * (max / min)^n                     both endpoints must be > 0
//   Skew      plain = min + (max - min) * n^skew              skew == 1 is exactly Linear
//   Discrete  steps values evenly spaced over [min, max]; normalized [0, 1] is cut into
//   Enum      `steps` half-open buckets of EQUAL WIDTH 1/steps, bucket i holding value i;
//   Bool      the normalized value reported back for value i is the endpoint i/(steps - 1).
//
//   Inverted ranges (max < min) are legal for every kind and simply make toPlain decreasing.
//   toPlain(0) is exactly min and toPlain(1) is exactly max for the continuous kinds.
//
// ROUND-TRIP ACCURACY (the roadmap's Phase 2 exit criterion is 1e-6). Every mapping is evaluated
// in double, so the implementation contributes nothing: the only error is the rounding of the
// returned float, and the achievable accuracy is therefore a property of the RANGE.
//
//   plain -> normalized -> plain is NOT exact in general, and the claim that it is (made in an
//   earlier revision of this comment) was wrong. Measured over 200k points: logarithmic(20,
//   20000) round trips 1000 Hz to 1000.000061 and 440 Hz to 440.000031, worst relative error
//   2.5e-7, with only 22 % of values bit-exact; linear(-60, 12) is bit-exact for 65 % of values
//   with a worst absolute error of 1.4e-6 (near zero, where the relative measure is meaningless);
//   skewed(0, 1, 0.5) happens to be exact throughout. All of this is inside the 1e-6 criterion.
//
//   What DOES hold, and is the property that matters, is IDEMPOTENCE FROM THE SECOND ROUND TRIP:
//   the first pass may move a value by an ulp or two, and every pass after that returns it
//   unchanged. Presets store plain values, so without this a value would drift a little on every
//   save/load cycle; with it, a preset saved and reloaded any number of times is stable.
//   Stepped kinds are the exception and are exact: a legal step value returns bit for bit, and a
//   value between steps snaps to the nearest one, which is the intended behaviour, not an error.
//
//   normalized -> plain -> normalized is limited by how finely a float plain value resolves the
//   range near the point in question, i.e. by 2^-24 divided by the local slope d(plain)/dn
//   expressed as a fraction of the span:
//
//     Linear   <= 2^-24 * max(|min|,|max|) / |max - min|      (0 for [0,1], 3.9e-7 for [100,110])
//     Log      <= 2^-24 * log2(e) / |log2(max / min)|         (1.5e-8 for 20 Hz .. 20 kHz)
//     Skew     the Linear bound divided by skew * n^(skew-1)  (4.8e-7 at exponent 1/8, 0 at 4)
//     Stepped  EXACT: toNormalized(toPlain(n)) == snap(n) bit for bit, and
//              toPlain(toNormalized(p)) == p for every legal step value p.
//
// Ordinary parameter ranges sit one to four orders of magnitude inside the 1e-6 criterion. Two
// shapes cannot meet it, and no implementation could, because two different normalized values
// land on the SAME float plain value: a range whose offset dwarfs its width (Linear over
// [1000, 1001]: 6e-5) and a steep Skew away from zero (`skewed(20, 20000, 5)`: 8.6e-3 near the
// bottom). Both have a right answer - Linear over [0, 1] scaled by the product, and
// `logarithmic` - and `skewed` says so. What always holds, and is what the tests assert over the
// pathological cases, is that the round-trip error never exceeds the width of the float plain
// value's own preimage: the inverse is as exact as the representation permits.

#include <cmath>
#include <cstdint>
#include <limits>

namespace keel::params {

/// How a normalized value in [0, 1] becomes a plain value in DSP units.
enum class MappingKind : std::uint8_t {
    Linear,    ///< Uniform: plain = min + (max - min) * n.
    Log,       ///< Constant ratio per unit of n: plain = min * (max / min)^n. Endpoints > 0.
    Skew,      ///< Power law: plain = min + (max - min) * n^skew.
    Discrete,  ///< `steps` evenly spaced plain values.
    Bool,      ///< Two-step Discrete; plain is min (false) or max (true).
    Enum,      ///< `steps` evenly spaced plain values, indices 0 .. steps - 1, with labels.
};

namespace detail {

/// Skew exponents are clamped to this range. The bound is measured, not arbitrary: for the
/// canonical case (a plain range starting at 0) `toPlain` computes n^skew, which underflows
/// float below n^skew < 2^-126 and loses the relative precision the inverse needs. The
/// normalized round trip stays at 5.4e-10 at exponent 8 and degrades to 3e-5 at 10 and 1.5e-3
/// at 16, so 8 (and its reciprocal) is where the 1e-6 criterion still holds with four orders of
/// margin. Ranges that need more curve than that are logarithmic ranges: use MappingKind::Log.
inline constexpr float kMinSkew = 0.125f;
inline constexpr float kMaxSkew = 8.0f;

/// Largest number of discrete steps. The bound follows from the two conventions colliding:
/// buckets are 1/steps wide but step i is represented by i/(steps - 1), which sits a fraction
/// i/(steps - 1) of the way into bucket i - within 1/(steps - 1) of the bucket's upper edge for
/// the second-highest step. A float normalized value carries an error of 2^-24 * steps once
/// multiplied out, so `snap` lands back in its own bucket only while steps * 2^-24 < 1/(steps-1),
/// i.e. steps^2 < 2^24. 4096 is the largest power of two that satisfies it (verified exact for
/// every step at 4096 and wrong for 127 of 65536), and it is far beyond any real parameter:
/// MIDI is 128 values, a semitone table 121, a 0.1 % resolution control 1001.
inline constexpr int kMaxSteps = 4096;

/// std::isfinite is not constexpr in C++20; this is. NaN fails the self-comparison and the
/// infinities fail the bounds.
[[nodiscard]] constexpr bool isFiniteFloat(float value) noexcept
{
    return (value == value) && (value <= (std::numeric_limits<float>::max)()) &&
           (value >= -(std::numeric_limits<float>::max)());
}

/// Clamp to [0, 1] mapping NaN to 0 (NaN fails both comparisons and falls to the lower bound).
[[nodiscard]] constexpr float clamp01(float value) noexcept
{
    const float lower = (value > 0.0f) ? value : 0.0f;
    return (lower < 1.0f) ? lower : 1.0f;
}

/// Clamp to [low, high] mapping NaN to `low`. Precondition: low <= high.
[[nodiscard]] constexpr double clampDouble(double value, double low, double high) noexcept
{
    const double lower = (value > low) ? value : low;
    return (lower < high) ? lower : high;
}

/// Clamp to [low, high]. Precondition: low <= high.
[[nodiscard]] constexpr int clampInt(int value, int low, int high) noexcept
{
    return (value < low) ? low : ((value > high) ? high : value);
}

}  // namespace detail

/// Pure, stateless conversion between a normalized value in [0, 1] and a plain value.
///
/// Thread roles: any. Every member is noexcept, allocation free, lock free, bounded and free of
/// global state, so the conversions may be called from process() (they are, once per parameter
/// per control tick).
///
/// Preconditions: none. Every input is clamped and every degenerate field configuration has a
/// defined finite result; see the per-member comments and `isValid()`.
///
/// Object semantics: aggregate, trivially copyable, a plain value type inside `Spec`.
struct Mapping {
    MappingKind kind = MappingKind::Linear;

    /// Plain value at normalized 0 and at normalized 1. `max < min` is a legal inverted range.
    /// A non-finite `min` reads as 0 and a non-finite `max` as 1 (and `isValid()` is false).
    float min = 0.0f;
    float max = 1.0f;

    /// Skew only. plain = min + (max - min) * n^skew, so skew == 1 is exactly Linear,
    /// skew > 1 spends more of the knob on the low end of the range (fine control near `min`)
    /// and skew < 1 on the high end. Clamped to [1/8, 8]; a non-finite or non-positive skew
    /// reads as 1 (Linear).
    float skew = 1.0f;

    /// Discrete/Enum: the number of distinct values, at least 2. Bool always behaves as 2
    /// whatever this field says. Values below 1 read as 1 (a single value: `min`) and values
    /// above `detail::kMaxSteps` (4096) are clamped. Ignored by the continuous kinds.
    int steps = 0;

    // ---- Factories ----------------------------------------------------------------------

    /// Uniform range. Either order of the endpoints is allowed.
    [[nodiscard]] static constexpr Mapping linear(float minPlain, float maxPlain) noexcept
    {
        return Mapping{MappingKind::Linear, minPlain, maxPlain, 1.0f, 0};
    }

    /// Constant-ratio range, the right choice for frequency and time. BOTH endpoints must be
    /// strictly positive; if either is not, the mapping is not `isValid()` and every conversion
    /// falls back to the Linear formula over the same endpoints (finite, monotone, obviously
    /// wrong rather than silently astronomical).
    [[nodiscard]] static constexpr Mapping logarithmic(float minPlain, float maxPlain) noexcept
    {
        return Mapping{MappingKind::Log, minPlain, maxPlain, 1.0f, 0};
    }

    /// Power-law range: plain = min + (max - min) * n^exponent. See `skew` for the convention.
    ///
    /// USE `logarithmic` FOR RANGES THAT SPAN ORDERS OF MAGNITUDE. An exponent above 1 combined
    /// with a `minPlain` far from zero relative to the span compresses the bottom of the range
    /// below what a float plain value can resolve: `skewed(20, 20000, 5)` - the exponent that
    /// puts the geometric mean at the knob's midpoint - cannot round trip better than 8.6e-3
    /// near the bottom, because a normalized 0.0086 and a normalized 0 both land on the float
    /// 20.0. `logarithmic(20, 20000)` gives the same curve and round trips to 1.5e-8. Skew is
    /// for mild reshaping of a range float can already resolve.
    [[nodiscard]] static constexpr Mapping skewed(float minPlain, float maxPlain, float exponent) noexcept
    {
        return Mapping{MappingKind::Skew, minPlain, maxPlain, exponent, 0};
    }

    /// `count` evenly spaced values from minPlain to maxPlain inclusive; the spacing is
    /// (maxPlain - minPlain) / (count - 1). count must be at least 2.
    [[nodiscard]] static constexpr Mapping discrete(float minPlain, float maxPlain, int count) noexcept
    {
        return Mapping{MappingKind::Discrete, minPlain, maxPlain, 1.0f, count};
    }

    /// Two-step Discrete over 0 and 1: plain 0 is false, plain 1 is true.
    [[nodiscard]] static constexpr Mapping boolean() noexcept
    {
        return Mapping{MappingKind::Bool, 0.0f, 1.0f, 1.0f, 2};
    }

    /// `count` values whose plain values are the indices 0 .. count - 1, to be labelled by
    /// `Spec::enumLabels`. count must be at least 2.
    [[nodiscard]] static constexpr Mapping enumerated(int count) noexcept
    {
        return Mapping{MappingKind::Enum, 0.0f, static_cast<float>(count > 1 ? count - 1 : 0), 1.0f, count};
    }

    // ---- Shape ---------------------------------------------------------------------------

    /// True when the mapping is well formed. False mappings still convert (totality above) but
    /// `Table::Builder` refuses them, so an invalid mapping cannot reach a shipped layout.
    /// Requires: finite endpoints, min != max, and per kind - Log both endpoints > 0; Skew a
    /// finite exponent inside [1/16, 16]; Discrete and Enum 2 <= steps <= 65536; Bool steps == 2.
    [[nodiscard]] constexpr bool isValid() const noexcept
    {
        if (!detail::isFiniteFloat(min) || !detail::isFiniteFloat(max) || min == max) {
            return false;
        }
        switch (kind) {
        case MappingKind::Linear:
            return true;
        case MappingKind::Log:
            return min > 0.0f && max > 0.0f;
        case MappingKind::Skew:
            return detail::isFiniteFloat(skew) && skew >= detail::kMinSkew && skew <= detail::kMaxSkew;
        case MappingKind::Discrete:
        case MappingKind::Enum:
            return steps >= 2 && steps <= detail::kMaxSteps;
        case MappingKind::Bool:
            return steps == 2;
        }
        return false;  // an out-of-range MappingKind value
    }

    /// True for Discrete, Bool and Enum: the kinds whose plain values form a finite set.
    [[nodiscard]] constexpr bool isStepped() const noexcept
    {
        return kind == MappingKind::Discrete || kind == MappingKind::Bool || kind == MappingKind::Enum;
    }

    /// Number of distinct plain values for a stepped kind (always >= 1, clamped as `steps`
    /// documents); 0 for the continuous kinds.
    [[nodiscard]] constexpr int stepCount() const noexcept
    {
        return isStepped() ? effectiveSteps() : 0;
    }

    /// `min` with a non-finite value replaced by 0. Every conversion uses this, not `min`.
    [[nodiscard]] constexpr float minPlain() const noexcept
    {
        return detail::isFiniteFloat(min) ? min : 0.0f;
    }

    /// `max` with a non-finite value replaced by 1. Every conversion uses this, not `max`.
    [[nodiscard]] constexpr float maxPlain() const noexcept
    {
        return detail::isFiniteFloat(max) ? max : 1.0f;
    }

    /// Lower and upper bound of the plain range, ordered (they swap for an inverted range).
    [[nodiscard]] constexpr float lowPlain() const noexcept
    {
        const float a = minPlain();
        const float b = maxPlain();
        return (a < b) ? a : b;
    }
    [[nodiscard]] constexpr float highPlain() const noexcept
    {
        const float a = minPlain();
        const float b = maxPlain();
        return (a > b) ? a : b;
    }

    /// `plain` clamped into the plain range. A non-finite input clamps to `lowPlain()`. Does not
    /// snap: use `toPlain(toNormalized(p))` for that.
    [[nodiscard]] constexpr float clampPlain(float plain) const noexcept
    {
        const float low = lowPlain();
        const float high = highPlain();
        const float lower = (plain > low) ? plain : low;  // NaN -> low
        return (lower < high) ? lower : high;
    }

    // ---- Conversions -----------------------------------------------------------------------

    /// Normalized -> plain. `normalized` is clamped to [0, 1] (NaN reads as 0). The result is
    /// always finite and always inside the plain range; toPlain(0) is exactly `min` and
    /// toPlain(1) exactly `max`. Monotone: non-decreasing when max >= min, non-increasing when
    /// max < min - strictly so for the continuous kinds, as a staircase for the stepped ones.
    [[nodiscard]] float toPlain(float normalized) const noexcept
    {
        if (isStepped()) {
            return plainOfStep(stepOf(normalized));
        }

        const float n = detail::clamp01(normalized);
        const float atZero = minPlain();
        const float atOne = maxPlain();
        if (n == 0.0f) {
            return atZero;  // exact endpoints, and the only values a degenerate range produces
        }
        if (n == 1.0f) {
            return atOne;
        }

        const double a = static_cast<double>(atZero);
        const double b = static_cast<double>(atOne);
        if (kind == MappingKind::Log && atZero > 0.0f && atOne > 0.0f) {
            // a * (b / a)^n. One ratio, one log2, one exp2: more accurate than the difference
            // of two logarithms for a narrow range, and one libm call cheaper.
            return static_cast<float>(a * std::exp2(static_cast<double>(n) * std::log2(b / a)));
        }
        if (kind == MappingKind::Skew) {
            const float s = effectiveSkew();
            const double y = (s == 1.0f) ? static_cast<double>(n)
                                         : std::pow(static_cast<double>(n), static_cast<double>(s));
            return static_cast<float>(a + (b - a) * y);
        }
        // Linear, and the fallback for a Log mapping with a non-positive endpoint.
        return static_cast<float>(a + (b - a) * static_cast<double>(n));
    }

    /// Plain -> normalized. `plain` is clamped into the plain range first (NaN reads as
    /// `lowPlain()`), so the result is always finite and always in [0, 1]. Exactly 0 at `min`
    /// and exactly 1 at `max`. A degenerate range (min == max) has no inverse and returns 0.
    /// For a stepped kind the plain value snaps to the NEAREST legal value and the result is
    /// that step's normalized endpoint, i / (steps - 1).
    [[nodiscard]] float toNormalized(float plain) const noexcept
    {
        if (isStepped()) {
            return normalizedOfStep(stepOfPlain(plain));
        }

        const float atZero = minPlain();
        const float atOne = maxPlain();
        if (atZero == atOne) {
            return 0.0f;  // not invertible
        }
        const float p = clampPlain(plain);
        if (p == atZero) {
            return 0.0f;
        }
        if (p == atOne) {
            return 1.0f;
        }

        const double a = static_cast<double>(atZero);
        const double b = static_cast<double>(atOne);
        const double v = static_cast<double>(p);
        if (kind == MappingKind::Log && atZero > 0.0f && atOne > 0.0f) {
            return static_cast<float>(detail::clampDouble(std::log2(v / a) / std::log2(b / a), 0.0, 1.0));
        }
        const double u = detail::clampDouble((v - a) / (b - a), 0.0, 1.0);
        if (kind == MappingKind::Skew) {
            const float s = effectiveSkew();
            if (s != 1.0f) {
                return static_cast<float>(std::pow(u, 1.0 / static_cast<double>(s)));
            }
        }
        return static_cast<float>(u);
    }

    /// Snaps a normalized value to the nearest legal normalized value: the identity (clamped to
    /// [0, 1]) for the continuous kinds, and the endpoint representative i / (steps - 1) of the
    /// bucket containing `normalized` for the stepped ones. Idempotent, and consistent with the
    /// conversions: `toNormalized(toPlain(n)) == snap(n)` bit for bit, for every kind.
    ///
    /// Note the deliberate asymmetry the equal-bucket rule creates: buckets are cut at
    /// i / steps but represented by i / (steps - 1), so with 3 steps a normalized 0.32 falls in
    /// bucket 0 and snaps to 0.0 even though 0.5 is numerically nearer. Bucketing normalized
    /// space uniformly is what makes every step equally reachable by a knob drag or a host
    /// automation ramp; reporting the endpoint is what makes a Bool report exactly 0 or 1 and
    /// the last enum entry exactly 1.
    [[nodiscard]] float snap(float normalized) const noexcept
    {
        return isStepped() ? normalizedOfStep(stepOf(normalized)) : detail::clamp01(normalized);
    }

    // ---- Stepped-kind detail ---------------------------------------------------------------
    //
    // Meaningful only when isStepped(); the continuous kinds behave as a single step at `min`.

    /// Index of the bucket containing `normalized`: floor(n * steps), clamped to
    /// [0, steps - 1]. Every step owns exactly 1/steps of [0, 1]; the last bucket is closed so
    /// that n == 1 lands on the last step.
    [[nodiscard]] int stepOf(float normalized) const noexcept
    {
        const int count = effectiveSteps();
        const double n = static_cast<double>(detail::clamp01(normalized));
        const int index = static_cast<int>(n * static_cast<double>(count));  // n >= 0, so floor
        return detail::clampInt(index, 0, count - 1);
    }

    /// Index of the step whose plain value is NEAREST `plain` (ties away from `min`), clamped
    /// into range. This is a different quantiser from `stepOf`: normalized space is bucketed
    /// uniformly, plain space snaps to the nearest legal value.
    [[nodiscard]] int stepOfPlain(float plain) const noexcept
    {
        const int count = effectiveSteps();
        if (count <= 1) {
            return 0;
        }
        const double a = static_cast<double>(minPlain());
        const double b = static_cast<double>(maxPlain());
        if (a == b) {
            return 0;
        }
        const double u = detail::clampDouble((static_cast<double>(clampPlain(plain)) - a) / (b - a), 0.0, 1.0);
        const int index = static_cast<int>(u * static_cast<double>(count - 1) + 0.5);
        return detail::clampInt(index, 0, count - 1);
    }

    /// Plain value of step `index` (clamped into range): min + (max - min) * i / (steps - 1),
    /// exactly `min` at i == 0 and exactly `max` at i == steps - 1. A single-step mapping
    /// returns `min`.
    [[nodiscard]] float plainOfStep(int index) const noexcept
    {
        const int count = effectiveSteps();
        const int i = detail::clampInt(index, 0, count - 1);
        const float atZero = minPlain();
        const float atOne = maxPlain();
        if (count <= 1 || i == 0) {
            return atZero;
        }
        if (i == count - 1) {
            return atOne;
        }
        const double a = static_cast<double>(atZero);
        const double b = static_cast<double>(atOne);
        return static_cast<float>(
            a + (b - a) * (static_cast<double>(i) / static_cast<double>(count - 1)));
    }

    /// Normalized value reported for step `index` (clamped into range): i / (steps - 1), so 0
    /// for the first step and exactly 1 for the last. A single-step mapping returns 0.
    [[nodiscard]] float normalizedOfStep(int index) const noexcept
    {
        const int count = effectiveSteps();
        const int i = detail::clampInt(index, 0, count - 1);
        if (count <= 1) {
            return 0.0f;
        }
        return static_cast<float>(static_cast<double>(i) / static_cast<double>(count - 1));
    }

    /// `steps` after clamping: 2 for Bool whatever the field says, otherwise the field clamped
    /// to [1, 65536]. Always >= 1, so no conversion can divide by zero.
    [[nodiscard]] constexpr int effectiveSteps() const noexcept
    {
        if (kind == MappingKind::Bool) {
            return 2;
        }
        return detail::clampInt(steps, 1, detail::kMaxSteps);
    }

    /// `skew` after clamping: 1 when it is non-finite or non-positive, otherwise clamped to
    /// [1/16, 16]. Always finite and strictly positive.
    [[nodiscard]] constexpr float effectiveSkew() const noexcept
    {
        if (!detail::isFiniteFloat(skew) || skew <= 0.0f) {
            return 1.0f;
        }
        return (skew < detail::kMinSkew) ? detail::kMinSkew
                                         : ((skew > detail::kMaxSkew) ? detail::kMaxSkew : skew);
    }
};

// ---- Physical units (KR-03 of the Electrical Abstractions work, 2026-12-10) -----------------------

/// The SI unit of a parameter whose plain value is a physical quantity: a component value or a
/// device parameter of a circuit model. `None` is an ordinary parameter, the default, with no
/// declared device range; `Dimensionless` is a physical quantity without a unit (an emission
/// coefficient, a damping ratio) whose range is still a device range. A parameter that declares a
/// unit other than `None` is displayed with SI prefixes and refuses, rather than clamps, a typed or
/// stored value outside its range (spec.hpp, `Spec::physicalUnit`).
enum class PhysicalUnit : std::uint8_t {
    None,
    Volt,
    Ampere,
    Ohm,
    Farad,
    Henry,
    Kelvin,
    Hertz,
    Dimensionless,
};

/// The symbol `format` writes after the SI prefix: "V", "A", "Ohm", "F", "H", "K", "Hz"; empty for
/// `None` and `Dimensionless`. ASCII on purpose: every host, export and preset file shows it.
[[nodiscard]] constexpr const char* physicalUnitSymbol(PhysicalUnit unit) noexcept
{
    switch (unit) {
    case PhysicalUnit::Volt: return "V";
    case PhysicalUnit::Ampere: return "A";
    case PhysicalUnit::Ohm: return "Ohm";
    case PhysicalUnit::Farad: return "F";
    case PhysicalUnit::Henry: return "H";
    case PhysicalUnit::Kelvin: return "K";
    case PhysicalUnit::Hertz: return "Hz";
    case PhysicalUnit::None:
    case PhysicalUnit::Dimensionless: return "";
    }
    return "";
}

/// The unit's name in exports and preset schemas: "volt", "ampere", "ohm", "farad", "henry",
/// "kelvin", "hertz", "dimensionless", or "none".
[[nodiscard]] constexpr const char* physicalUnitName(PhysicalUnit unit) noexcept
{
    switch (unit) {
    case PhysicalUnit::Volt: return "volt";
    case PhysicalUnit::Ampere: return "ampere";
    case PhysicalUnit::Ohm: return "ohm";
    case PhysicalUnit::Farad: return "farad";
    case PhysicalUnit::Henry: return "henry";
    case PhysicalUnit::Kelvin: return "kelvin";
    case PhysicalUnit::Hertz: return "hertz";
    case PhysicalUnit::Dimensionless: return "dimensionless";
    case PhysicalUnit::None: return "none";
    }
    return "none";
}

/// A physically valid range: the values a device can take, in the unit's SI base (ohms, not
/// kilohms; amperes, not microamperes). Build one with `of`, which picks the mapping a knob over
/// the range should have, or spell out all four fields.
struct PhysicalRange {
    double min = 0.0;
    double max = 1.0;
    PhysicalUnit unit = PhysicalUnit::Dimensionless;
    bool logarithmic = false;

    /// The range with the default mapping for its unit: logarithmic for resistance, capacitance,
    /// inductance and current when the range is positive (a bias current from 1 uA to 500 uA, a
    /// capacitor from 1 nF to 10 uF), linear otherwise. KR-03 asked for resistance, capacitance
    /// and bias current; inductance spans decades the same way, so it is included.
    [[nodiscard]] static constexpr PhysicalRange of(double minimum, double maximum, PhysicalUnit unit) noexcept
    {
        const bool decades = unit == PhysicalUnit::Ohm || unit == PhysicalUnit::Farad || unit == PhysicalUnit::Henry ||
                             unit == PhysicalUnit::Ampere;
        return PhysicalRange{minimum, maximum, unit, decades && minimum > 0.0 && maximum > 0.0};
    }
};

/// The mapping a parameter over `range` uses: `logarithmic(min, max)` or `linear(min, max)`, the
/// endpoints narrowed to float (plain values are float; 1e-15 F is well inside its range).
[[nodiscard]] constexpr Mapping physicalMapping(const PhysicalRange& range) noexcept
{
    const auto low = static_cast<float>(range.min);
    const auto high = static_cast<float>(range.max);
    return range.logarithmic ? Mapping::logarithmic(low, high) : Mapping::linear(low, high);
}

}  // namespace keel::params
