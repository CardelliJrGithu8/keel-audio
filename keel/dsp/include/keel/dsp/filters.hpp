#pragma once

// Per-sample filter primitives: a TPT one-pole, an RBJ biquad with its coefficient designers,
// a Cytomic/Simper TPT state-variable filter split into coefficients and state, and a DC
// blocker. All of them are trivially copyable value types with no owned memory, and every
// entry point is real-time safe (no allocation, no locks, no I/O). Only the designers and the
// configure()/set() functions call libm; tick() is arithmetic only.
//
// Binding conventions (legacy/substrate/docs/architecture/04-realtime-and-threading.md and the util
// critique's FILTERS section):
//
//   * Every coefficient is computed in double and cast to float exactly once, so a designer's
//     result is the correctly rounded float of the double formula.
//   * Cutoffs are clamped to [0, kMaxCutoffRatio * sampleRate] (biquad designers to
//     [kMinBiquadFrequency, ...]), Q to [kMinQ, kMaxQ] and shelf/peak gains to
//     [-kMaxGainDb, kMaxGainDb], so tan() never reaches its pole at Nyquist, 1/Q never
//     overflows and no coefficient becomes infinite. NaN inputs land on the lower clamp.
//   * Every recursive filter adds dsp::kAntiDenormal to its INPUT, never to its state: the
//     resulting output offset is -300 dB and is removed by any high-pass, whereas nudging the
//     state would inject the offset into the feedback path. The one filter this cannot rescue
//     is DcBlocker, which removes DC by construction; see its documentation.
//   * The biquad runs in Transposed Direct Form II, and its coefficients may be replaced between
//     any two samples (the granular pool re-designs per grain; legacy/substrate/docs/architecture/
//     09-granular-engine-design.md). That keeps a hop's peak where the canonical direct form II
//     multiplies its state by the new zeros, but it does not make a hop free: a corner hop DOWNWARD
//     leaves a transient, measured in the Biquad's documentation below. A corner that moves in
//     steps belongs on the SVF.
//   * OnePole::tick() performs ONE state update and returns both outputs; there is
//     deliberately no lp(x)/hp(x) pair, because calling both would double-step the filter.
//
// Numerical note: the designers are exact to a float rounding of the double formula, but the
// filters they feed are direct forms. At very low cutoffs relative to the sample rate the
// difference 1 + a1 + a2 cancels catastrophically in float (a 1 Hz lowpass at 192 kHz keeps
// about two significant digits of its DC gain) while remaining stable and bounded. Use the
// SVF, whose coefficients do not cancel, for very low or heavily modulated cutoffs.

#include <keel/base/assert.hpp>
#include <keel/dsp/math.hpp>

#include <cmath>
#include <type_traits>

namespace keel::dsp {

/// Highest cutoff any designer accepts, as a fraction of the sample rate. 0.49 keeps
/// tan(pi * fc / fs) finite (31.8 at the limit) and the bilinear warping tame.
inline constexpr double kMaxCutoffRatio = 0.49;

/// Lowest centre frequency the biquad designers accept, in Hz. Below this the RBJ formulas
/// lose all precision in float (see the numerical note above).
inline constexpr double kMinBiquadFrequency = 1.0;

/// Q clamp. The lower bound keeps 1/Q finite, the upper bound keeps the poles resolvable in
/// float at musically useful cutoffs.
inline constexpr double kMinQ = 0.025;
inline constexpr double kMaxQ = 100.0;

/// Peak/shelf gain clamp in dB. +-48 dB keeps the shelf coefficients (which scale with
/// A = 10^(dB/40), and the shelf gain with A^2) inside three digits.
inline constexpr double kMaxGainDb = 48.0;

/// Default corner frequency of DcBlocker.
inline constexpr float kDefaultDcBlockerHz = 10.0f;

namespace filter_detail {

/// Clamp that maps NaN to `low`: NaN fails `v > low`, so it lands on the lower bound and the
/// designers can never produce a NaN coefficient. Precondition: low <= high.
[[nodiscard]] constexpr double clampSafe(double v, double low, double high) noexcept
{
    const double lo = (v > low) ? v : low;
    return (lo < high) ? lo : high;
}

/// Clamps a cutoff to [lowest, kMaxCutoffRatio * sampleRate], keeping the interval non-empty
/// even for absurdly low sample rates. Precondition: sampleRate > 0.
[[nodiscard]] inline double clampCutoff(double hz, double sampleRate, double lowest) noexcept
{
    KEEL_ASSERT(sampleRate > 0.0);
    const double nyquistLimit = kMaxCutoffRatio * sampleRate;
    const double highest = (nyquistLimit > lowest) ? nyquistLimit : lowest;
    return clampSafe(hz, lowest, highest);
}

/// The two quantities every RBJ design shares: cos(w0) and alpha = sin(w0) / (2 Q), with the
/// centre frequency and Q clamped. Precondition: sampleRate > 0.
struct RbjTerms {
    double cosw;
    double alpha;
};

[[nodiscard]] inline RbjTerms rbjTerms(double hz, double q, double sampleRate) noexcept
{
    const double f0 = clampCutoff(hz, sampleRate, kMinBiquadFrequency);
    const double qc = clampSafe(q, kMinQ, kMaxQ);
    const double w = kTwoPiD * f0 / sampleRate;
    return RbjTerms{std::cos(w), std::sin(w) / (2.0 * qc)};
}

/// A = 10^(dB/40) with dB clamped to [-kMaxGainDb, kMaxGainDb]. The peak/shelf gain is A^2.
[[nodiscard]] inline double gainAmplitude(double gainDb) noexcept
{
    return std::pow(10.0, clampSafe(gainDb, -kMaxGainDb, kMaxGainDb) / 40.0);
}

}  // namespace filter_detail

// ------------------------------------------------------------------------------------------------
// One-pole (topology-preserving transform)
// ------------------------------------------------------------------------------------------------

/// One-pole low-pass/high-pass pair with a single shared state, as used for control smoothing,
/// tilt EQ and the tone stage of a grain.
///
/// Thread role: a single role owns an instance; set() and tick() are both real-time safe
/// (set() calls tan() once, tick() is arithmetic only). No allocation ever.
///
/// tick() advances the state once and returns both outputs, and lp + hp equals the (anti-
/// denormal offset) input by construction. Calling it twice with the same input gives
/// different results: it is a state update, not a query.
class OnePole {
public:
    /// The two outputs of one state update. hp is the input minus lp.
    struct Out {
        float lp;
        float hp;
    };

    /// Sets the -3 dB cutoff. `hz` is clamped to [0, kMaxCutoffRatio * sampleRate]; 0 freezes
    /// the state (lp holds its value, hp becomes the input minus that value) and NaN clamps to
    /// 0. Precondition: sampleRate > 0. Real-time safe (one tan()).
    void set(float hz, double sampleRate) noexcept
    {
        const double fc = filter_detail::clampCutoff(static_cast<double>(hz), sampleRate, 0.0);
        const double g = std::tan(kPiD * fc / sampleRate);
        g_ = static_cast<float>(g / (1.0 + g));
    }

    /// Advances the filter by one sample and returns both outputs. Real-time safe.
    [[nodiscard]] Out tick(float x) noexcept
    {
        const float in = x + kAntiDenormal;
        const float v = (in - s_) * g_;
        const float lp = v + s_;
        s_ = lp + v;
        return Out{lp, in - lp};
    }

    /// Clears the state; the next lp output starts from 0.
    void reset() noexcept { s_ = 0.0f; }

    /// The embedded integrator gain G = g / (1 + g), g = tan(pi fc / fs). 0 when fc == 0.
    [[nodiscard]] float coefficient() const noexcept { return g_; }
    [[nodiscard]] float state() const noexcept { return s_; }

private:
    float g_ = 0.0f;
    float s_ = 0.0f;
};

static_assert(std::is_trivially_copyable_v<OnePole>);

// ------------------------------------------------------------------------------------------------
// Biquad
// ------------------------------------------------------------------------------------------------

/// a0-normalised biquad coefficients plus the RBJ cookbook designers.
///
/// Every designer computes in double with the clamps documented at the top of this header and
/// rounds each coefficient to float exactly once, so the result is reproducible from the
/// formula. All are real-time safe (a handful of libm calls, no allocation) and may be called
/// per tick or per grain. A default-constructed value is a pass-through (b0 = 1).
///
/// Arguments: `hz` is the centre/corner frequency, `q` the resonance (bandwidth for bandpass
/// and notch, shelf steepness for the shelves), `gainDb` the peak or shelf gain in dB. The
/// resulting peak/shelf gain is 10^(gainDb/20).
struct BiquadCoefficients {
    float b0 = 1.0f;
    float b1 = 0.0f;
    float b2 = 0.0f;
    float a1 = 0.0f;
    float a2 = 0.0f;

    [[nodiscard]] static BiquadCoefficients lowpass(double hz, double q, double sampleRate) noexcept;
    [[nodiscard]] static BiquadCoefficients highpass(double hz, double q, double sampleRate) noexcept;
    /// Constant 0 dB peak gain (the "skirt gain = Q" variant is not provided).
    [[nodiscard]] static BiquadCoefficients bandpass(double hz, double q, double sampleRate) noexcept;
    [[nodiscard]] static BiquadCoefficients notch(double hz, double q, double sampleRate) noexcept;
    [[nodiscard]] static BiquadCoefficients allpass(double hz, double q, double sampleRate) noexcept;
    [[nodiscard]] static BiquadCoefficients peaking(double hz, double q, double sampleRate, double gainDb) noexcept;
    [[nodiscard]] static BiquadCoefficients lowShelf(double hz, double q, double sampleRate, double gainDb) noexcept;
    [[nodiscard]] static BiquadCoefficients highShelf(double hz, double q, double sampleRate, double gainDb) noexcept;
};

static_assert(std::is_trivially_copyable_v<BiquadCoefficients>);

inline BiquadCoefficients BiquadCoefficients::lowpass(double hz, double q, double sampleRate) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double a0 = 1.0 + t.alpha;
    const double b0d = (1.0 - t.cosw) * 0.5 / a0;
    BiquadCoefficients c;
    c.b0 = static_cast<float>(b0d);
    c.b1 = static_cast<float>((1.0 - t.cosw) / a0);
    c.b2 = c.b0;
    c.a1 = static_cast<float>(-2.0 * t.cosw / a0);
    c.a2 = static_cast<float>((1.0 - t.alpha) / a0);
    return c;
}

inline BiquadCoefficients BiquadCoefficients::highpass(double hz, double q, double sampleRate) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double a0 = 1.0 + t.alpha;
    const double b0d = (1.0 + t.cosw) * 0.5 / a0;
    BiquadCoefficients c;
    c.b0 = static_cast<float>(b0d);
    c.b1 = static_cast<float>(-(1.0 + t.cosw) / a0);
    c.b2 = c.b0;
    c.a1 = static_cast<float>(-2.0 * t.cosw / a0);
    c.a2 = static_cast<float>((1.0 - t.alpha) / a0);
    return c;
}

inline BiquadCoefficients BiquadCoefficients::bandpass(double hz, double q, double sampleRate) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double a0 = 1.0 + t.alpha;
    BiquadCoefficients c;
    c.b0 = static_cast<float>(t.alpha / a0);
    c.b1 = 0.0f;
    c.b2 = static_cast<float>(-t.alpha / a0);
    c.a1 = static_cast<float>(-2.0 * t.cosw / a0);
    c.a2 = static_cast<float>((1.0 - t.alpha) / a0);
    return c;
}

inline BiquadCoefficients BiquadCoefficients::notch(double hz, double q, double sampleRate) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double a0 = 1.0 + t.alpha;
    BiquadCoefficients c;
    c.b0 = static_cast<float>(1.0 / a0);
    c.b1 = static_cast<float>(-2.0 * t.cosw / a0);
    c.b2 = c.b0;
    c.a1 = c.b1;
    c.a2 = static_cast<float>((1.0 - t.alpha) / a0);
    return c;
}

inline BiquadCoefficients BiquadCoefficients::allpass(double hz, double q, double sampleRate) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double a0 = 1.0 + t.alpha;
    BiquadCoefficients c;
    c.b0 = static_cast<float>((1.0 - t.alpha) / a0);
    c.b1 = static_cast<float>(-2.0 * t.cosw / a0);
    c.b2 = 1.0f;
    c.a1 = c.b1;
    c.a2 = c.b0;
    return c;
}

inline BiquadCoefficients BiquadCoefficients::peaking(double hz, double q, double sampleRate, double gainDb) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double amplitude = filter_detail::gainAmplitude(gainDb);
    const double a0 = 1.0 + t.alpha / amplitude;
    BiquadCoefficients c;
    c.b0 = static_cast<float>((1.0 + t.alpha * amplitude) / a0);
    c.b1 = static_cast<float>(-2.0 * t.cosw / a0);
    c.b2 = static_cast<float>((1.0 - t.alpha * amplitude) / a0);
    c.a1 = c.b1;
    c.a2 = static_cast<float>((1.0 - t.alpha / amplitude) / a0);
    return c;
}

inline BiquadCoefficients BiquadCoefficients::lowShelf(double hz, double q, double sampleRate, double gainDb) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double amplitude = filter_detail::gainAmplitude(gainDb);
    const double plus = amplitude + 1.0;
    const double minus = amplitude - 1.0;
    const double twoSqrtAlpha = 2.0 * std::sqrt(amplitude) * t.alpha;
    const double a0 = plus + minus * t.cosw + twoSqrtAlpha;
    BiquadCoefficients c;
    c.b0 = static_cast<float>(amplitude * (plus - minus * t.cosw + twoSqrtAlpha) / a0);
    c.b1 = static_cast<float>(2.0 * amplitude * (minus - plus * t.cosw) / a0);
    c.b2 = static_cast<float>(amplitude * (plus - minus * t.cosw - twoSqrtAlpha) / a0);
    c.a1 = static_cast<float>(-2.0 * (minus + plus * t.cosw) / a0);
    c.a2 = static_cast<float>((plus + minus * t.cosw - twoSqrtAlpha) / a0);
    return c;
}

inline BiquadCoefficients BiquadCoefficients::highShelf(double hz, double q, double sampleRate, double gainDb) noexcept
{
    const filter_detail::RbjTerms t = filter_detail::rbjTerms(hz, q, sampleRate);
    const double amplitude = filter_detail::gainAmplitude(gainDb);
    const double plus = amplitude + 1.0;
    const double minus = amplitude - 1.0;
    const double twoSqrtAlpha = 2.0 * std::sqrt(amplitude) * t.alpha;
    const double a0 = plus - minus * t.cosw + twoSqrtAlpha;
    BiquadCoefficients c;
    c.b0 = static_cast<float>(amplitude * (plus + minus * t.cosw + twoSqrtAlpha) / a0);
    c.b1 = static_cast<float>(-2.0 * amplitude * (minus + plus * t.cosw) / a0);
    c.b2 = static_cast<float>(amplitude * (plus + minus * t.cosw - twoSqrtAlpha) / a0);
    c.a1 = static_cast<float>(2.0 * (minus - plus * t.cosw) / a0);
    c.a2 = static_cast<float>((plus - minus * t.cosw - twoSqrtAlpha) / a0);
    return c;
}

/// Second-order section in Transposed Direct Form II.
///
/// Thread role: a single role owns an instance; every member is real-time safe (tick() is nine
/// float operations, no libm, no allocation).
///
/// Coefficients may be replaced between any two samples and the state stays finite, but a hop is
/// NOT free, and what it costs depends on its direction. Measured by filters_test.cpp ("A Biquad
/// corner hop leaves a transient that the Svf does not"), each against the settled filter:
///   * A corner hop DOWNWARD, lowpass or highpass, leaves a transient, because the new recursion
///     re-reads a state built under the old corner. It grows about 20 dB per decade of the new
///     corner, and with Q. From 8 kHz on DC 0.5 at Q 0.7071: +10.3 dB to 1 kHz, +28.6 dB to
///     100 Hz (a peak of 13.5), +42.5 dB to 20 Hz. On noise to 20 Hz: +42.9 dB at Q 0.7071 and
///     +49.0 dB at Q 10, a peak of 638 from a +-0.5 input. A highpass 8 kHz to 100 Hz on noise:
///     +22.1 dB.
///   * A corner hop UPWARD keeps the peak, where the canonical direct form II multiplies its state
///     by the new zeros (lowpass 100 Hz to 8 kHz on DC 0.5: 0.578 against 1544). It can still put a
///     one-sample dip into low-frequency content: the same hop dips to 0.0999.
///   * The Svf holds DC exactly through both lowpass hops and stays within +3.9 dB of its settled
///     peak on the noise hops above.
/// So a corner that moves in steps should use the Svf. Hopping harder, between unrelated designs
/// across the whole clamp range, is guaranteed finite and nothing more ("Biquad stays finite under
/// extreme designs and coefficient hopping"). Check 8 of the DSP-unit conformance template records
/// the downward transient as a finding on the Biquad's own corner fixture
/// (tests/conformance/dsp/dsp_unit_conformance_test.cpp).
class Biquad {
public:
    void setCoefficients(const BiquadCoefficients& newCoefficients) noexcept { c_ = newCoefficients; }
    [[nodiscard]] const BiquadCoefficients& coefficients() const noexcept { return c_; }

    /// Filters one sample. Real-time safe. The input carries kAntiDenormal so the states never
    /// decay into the denormal range during silence.
    [[nodiscard]] float tick(float x) noexcept
    {
        const float in = x + kAntiDenormal;
        const float y = c_.b0 * in + s1_;
        s1_ = c_.b1 * in - c_.a1 * y + s2_;
        s2_ = c_.b2 * in - c_.a2 * y;
        return y;
    }

    /// Clears both state variables; the coefficients are kept.
    void reset() noexcept
    {
        s1_ = 0.0f;
        s2_ = 0.0f;
    }

    [[nodiscard]] float state1() const noexcept { return s1_; }
    [[nodiscard]] float state2() const noexcept { return s2_; }

private:
    BiquadCoefficients c_{};
    float s1_ = 0.0f;
    float s2_ = 0.0f;
};

static_assert(std::is_trivially_copyable_v<Biquad>);

// ------------------------------------------------------------------------------------------------
// State-variable filter (Cytomic / Andrew Simper, topology-preserving transform)
// ------------------------------------------------------------------------------------------------

/// SVF coefficients. Kept separate from the state because the granular pool stores both in
/// structure-of-arrays form (one coefficient array and one state array per grain slot; see
/// legacy/substrate/docs/architecture/09-granular-engine-design.md, filterState[4]).
struct SvfCoefficients {
    float a1 = 1.0f;
    float a2 = 0.0f;
    float a3 = 0.0f;
    float k = 1.0f;  ///< damping, 1 / Q

    /// Designs from a cutoff, a Q and a sample rate. `hz` is clamped to
    /// [0, kMaxCutoffRatio * sampleRate] and `q` to [kMinQ, kMaxQ]; NaN lands on the lower
    /// bound. All maths in double, one rounding per coefficient. Real-time safe (one tan()).
    /// Precondition: sampleRate > 0.
    [[nodiscard]] static SvfCoefficients make(double hz, double q, double sampleRate) noexcept;
};

static_assert(std::is_trivially_copyable_v<SvfCoefficients>);

inline SvfCoefficients SvfCoefficients::make(double hz, double q, double sampleRate) noexcept
{
    const double fc = filter_detail::clampCutoff(hz, sampleRate, 0.0);
    const double g = std::tan(kPiD * fc / sampleRate);
    const double k = 1.0 / filter_detail::clampSafe(q, kMinQ, kMaxQ);
    const double coefA1 = 1.0 / (1.0 + g * (g + k));
    const double coefA2 = g * coefA1;
    SvfCoefficients c;
    c.a1 = static_cast<float>(coefA1);
    c.a2 = static_cast<float>(coefA2);
    c.a3 = static_cast<float>(g * coefA2);
    c.k = static_cast<float>(k);
    return c;
}

/// The two integrator states of one SVF instance.
struct SvfState {
    float ic1eq = 0.0f;
    float ic2eq = 0.0f;
};

static_assert(std::is_trivially_copyable_v<SvfState>);

/// The three simultaneous outputs of one SVF state update.
struct SvfOut {
    float lp;
    float bp;
    float hp;
};

/// Advances one SVF by one sample. Real-time safe (no libm, no allocation, no branches).
/// The input carries kAntiDenormal so the integrator states never decay into the denormal
/// range. Identities that hold to float precision for every sample:
///     hp + k * bp + lp == input,   peak == lp - hp,   notch == input - k * bp.
[[nodiscard]] inline SvfOut svfTick(const SvfCoefficients& c, SvfState& s, float v0) noexcept
{
    const float in = v0 + kAntiDenormal;
    const float v3 = in - s.ic2eq;
    const float v1 = c.a1 * s.ic1eq + c.a2 * v3;
    const float v2 = s.ic2eq + c.a2 * s.ic1eq + c.a3 * v3;
    s.ic1eq = 2.0f * v1 - s.ic1eq;
    s.ic2eq = 2.0f * v2 - s.ic2eq;
    return SvfOut{v2, v1, in - c.k * v1 - v2};
}

/// Notch response derived from one svfTick() result: input - k * bp.
[[nodiscard]] constexpr float svfNotch(const SvfCoefficients& c, const SvfOut& out, float v0) noexcept
{
    return v0 - c.k * out.bp;
}

/// Peak (band-shelving) response derived from one svfTick() result: lp - hp.
[[nodiscard]] constexpr float svfPeak(const SvfOut& out) noexcept { return out.lp - out.hp; }

/// Allpass response derived from one svfTick() result: input - 2 k * bp.
[[nodiscard]] constexpr float svfAllpass(const SvfCoefficients& c, const SvfOut& out, float v0) noexcept
{
    return v0 - 2.0f * c.k * out.bp;
}

/// Standalone state-variable filter: coefficients and state in one object.
///
/// Thread role: a single role owns an instance; every member is real-time safe. Pool code that
/// needs structure-of-arrays storage uses SvfCoefficients/SvfState with svfTick() directly.
class Svf {
public:
    /// See SvfCoefficients::make(). Real-time safe (one tan()).
    void set(double hz, double q, double sampleRate) noexcept { c_ = SvfCoefficients::make(hz, q, sampleRate); }
    void setCoefficients(const SvfCoefficients& newCoefficients) noexcept { c_ = newCoefficients; }
    [[nodiscard]] const SvfCoefficients& coefficients() const noexcept { return c_; }
    [[nodiscard]] const SvfState& state() const noexcept { return s_; }

    /// Advances the filter by one sample and returns all three outputs. Real-time safe.
    [[nodiscard]] SvfOut tick(float x) noexcept { return svfTick(c_, s_, x); }

    /// Clears both integrator states; the coefficients are kept.
    void reset() noexcept { s_ = SvfState{}; }

private:
    SvfCoefficients c_{};
    SvfState s_{};
};

static_assert(std::is_trivially_copyable_v<Svf>);

// ------------------------------------------------------------------------------------------------
// DC blocker
// ------------------------------------------------------------------------------------------------

/// First-order DC blocker y[n] = x[n] - x[n-1] + R y[n-1] with R = exp(-2 pi hz / sampleRate),
/// so the corner frequency is independent of the sample rate (a fixed R would move from 38 Hz
/// at 48 kHz to 153 Hz at 192 kHz).
///
/// Thread role: a single role owns an instance; configure() calls exp() once, tick() is three
/// float operations. No allocation ever.
///
/// Behaviour and limits:
/// * A default-constructed blocker has R = 1, the hz = 0 limit, which is the identity in exact
///   arithmetic; configure() before use, because at R = 1 float rounding accumulates in the
///   running sum.
/// * There is no history, so the first output after construction or reset() equals the first
///   input; the DC component decays from there with time constant 1 / (2 pi hz).
/// * This is the one filter kAntiDenormal on the input cannot protect, because it removes
///   exactly the constant offset that keeps the others alive: with a constant input, x - x1 is
///   0 and y1 decays as R^n. Worse, it does not reach zero. Once y1 is denormal the spacing of
///   representable values is fixed at 2^-149, so R * y1 rounds back to y1 as soon as
///   (1 - R) |y1| falls below half of that: at 10 Hz / 48 kHz the state sticks at 5.4e-43
///   forever, leaving every later sample in denormal arithmetic (measured). The state is
///   therefore passed through dsp::flushDenormal, which math.h provides for exactly this
///   ("states can be flushed explicitly"): it is pure bit arithmetic, it changes no value at
///   or above FLT_MIN (-750 dB), and it makes the state reach exactly 0 after silence.
class DcBlocker {
public:
    /// Sets the corner frequency. `hz` is clamped to [0, kMaxCutoffRatio * sampleRate]; NaN
    /// clamps to 0 (identity). Precondition: sampleRate > 0. Real-time safe (one exp()).
    void configure(float hz, double sampleRate) noexcept
    {
        const double f = filter_detail::clampCutoff(static_cast<double>(hz), sampleRate, 0.0);
        r_ = static_cast<float>(std::exp(-kTwoPiD * f / sampleRate));
    }

    /// configure() at the default corner frequency of kDefaultDcBlockerHz.
    void configure(double sampleRate) noexcept { configure(kDefaultDcBlockerHz, sampleRate); }

    /// Filters one sample. Real-time safe. The output state is flushed (see above); the input
    /// state carries kAntiDenormal and is never denormal.
    [[nodiscard]] float tick(float x) noexcept
    {
        const float in = x + kAntiDenormal;
        const float y = flushDenormal(in - x1_ + r_ * y1_);
        x1_ = in;
        y1_ = y;
        return y;
    }

    /// Clears the input and output history; the corner frequency is kept.
    void reset() noexcept
    {
        x1_ = 0.0f;
        y1_ = 0.0f;
    }

    /// The pole radius R = exp(-2 pi hz / sampleRate).
    [[nodiscard]] float pole() const noexcept { return r_; }
    [[nodiscard]] float inputState() const noexcept { return x1_; }
    [[nodiscard]] float outputState() const noexcept { return y1_; }

private:
    float r_ = 1.0f;
    float x1_ = 0.0f;
    float y1_ = 0.0f;
};

static_assert(std::is_trivially_copyable_v<DcBlocker>);

}  // namespace keel::dsp
