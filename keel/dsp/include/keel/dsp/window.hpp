#pragma once

// Grain and analysis windows: closed forms, 1024-point tables with linear interpolation, and
// a bank of prebuilt tables indexed by (type, quantised shape) for real-time lookup.
//
// Conventions (all windows are defined on p in [0, 1], evaluated in double at build time):
//
//   Hann              0.5 - 0.5 cos(2 pi p)
//   Hamming           0.54 - 0.46 cos(2 pi p)                       endpoints 0.08 (classic)
//   Blackman          0.42 - 0.5 cos(2 pi p) + 0.08 cos(4 pi p)     evaluated in the factored
//                     form (1 - c)(0.34 - 0.16 c), c = cos(2 pi p), so endpoints are exactly 0
//   BlackmanHarris    0.35875 - 0.48829 cos(2 pi p) + 0.14128 cos(4 pi p) - 0.01168 cos(6 pi p)
//                     (endpoints 6e-5, by design)
//   Gaussian(shape)   sigma = 0.05 * 10^shape (0.05 .. 0.5); g(p) = exp(-0.5 ((p - 0.5)/sigma)^2);
//                     w = (g(p) - g(0)) / (1 - g(0))                 corrected: endpoints exactly 0
//   Tukey(shape)      alpha = shape; h = round(alpha/2 * N)/N [grid]; cosine tapers of width h,
//                     flat 1 between; alpha 0 -> rectangular, alpha 1 -> Hann
//   Trapezoid(shape)  a = round(shape * 0.5 * N)/N [grid]; linear ramps of width a, flat 1
//                     between; a = 0 -> rectangular, shape 1 -> Triangle bit-for-bit
//   Triangle          1 - |2p - 1|
//   Lanczos           sinc(2p - 1) = sin(pi (2p - 1)) / (pi (2p - 1)); 1 at p = 0.5, 0 at the ends
//   Exponential(shape) k = 1 + 9 shape; w = (e^{-kp} - e^{-k}) / (1 - e^{-k})  starts at 1, ends at 0
//   ReverseExponential Exponential evaluated at 1 - p
//   Breakpoint        product-supplied piecewise-linear points (x [grid] ascending in [0, 1],
//                     y in [0, 1]); the bank's 16 Breakpoint slots default to a Trapezoid with
//                     10 % ramps
//
// Parameters marked [grid] are quantised to multiples of 1/N (N = 1024) *before* tabulation so
// every kink of a piecewise-linear window lands on a table point and linear interpolation is
// exact between them; the closed form windowValue() is defined in terms of the same quantised
// parameter. N is divisible by 32 so the 16 shape steps of Tukey/Trapezoid land exactly.
//
// Symmetric types (everything except Exponential, ReverseExponential, Breakpoint) are built for
// k <= N/2 and mirrored (t[N - k] = t[k]) so at(p) == at(1 - p) bit-exactly on the grid.
//
// Discrete windows: at(n / M) for n in [0, M) is the periodic (DFT-even) M-point window used by
// the spectral module; at(n / (M - 1)) is the symmetric one.

#include <keel/base/platform.hpp>
#include <keel/base/result.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace keel::dsp {

enum class WindowType : std::uint8_t {
    Hann,
    Hamming,
    Blackman,
    BlackmanHarris,
    Gaussian,
    Tukey,
    Trapezoid,
    Triangle,
    Lanczos,
    Exponential,
    ReverseExponential,
    Breakpoint,
};

inline constexpr int kWindowTypeCount = 12;

/// True for types whose shape parameter changes the window (Gaussian, Tukey, Trapezoid,
/// Exponential, ReverseExponential, Breakpoint). Unshaped types share one table per bank.
[[nodiscard]] constexpr bool isShapedWindow(WindowType type) noexcept
{
    switch (type) {
    case WindowType::Gaussian:
    case WindowType::Tukey:
    case WindowType::Trapezoid:
    case WindowType::Exponential:
    case WindowType::ReverseExponential:
    case WindowType::Breakpoint:
        return true;
    case WindowType::Hann:
    case WindowType::Hamming:
    case WindowType::Blackman:
    case WindowType::BlackmanHarris:
    case WindowType::Triangle:
    case WindowType::Lanczos:
        return false;
    }
    return false;
}

/// True for types built by mirroring (w(p) == w(1 - p)).
[[nodiscard]] constexpr bool isSymmetricWindow(WindowType type) noexcept
{
    return type != WindowType::Exponential && type != WindowType::ReverseExponential &&
           type != WindowType::Breakpoint;
}

/// One vertex of a Breakpoint window. x in [0, 1] (quantised to the table grid when tabulated),
/// y in [0, 1].
struct BreakPoint {
    float x = 0.0f;
    float y = 0.0f;
};

/// Closed-form window value at p in [0, 1] with grid-quantised parameters (see the header
/// comment). shape01 is clamped to [0, 1]; the shape is used continuously (the bank quantises
/// it to steps before calling this). Breakpoint evaluates the bank's default slot content
/// (Trapezoid, 10 % ramps). Pure, allocation-free; intended for table construction and tests.
[[nodiscard]] double windowValue(WindowType type, float shape01, double p) noexcept;

/// Piecewise-linear value of a Breakpoint window at p in [0, 1]. Precondition:
/// validateBreakPoints(points) succeeded. x coordinates are quantised to the grid, the first is
/// forced to 0 and the last to 1; at a coincident x the later segment wins (a step).
[[nodiscard]] double breakpointValue(std::span<const BreakPoint> points, double p) noexcept;

/// Validates Breakpoint input: at least two points, every x and y finite and in [0, 1], x
/// non-decreasing. Non-real-time helper (does not allocate).
[[nodiscard]] keel::base::Status validateBreakPoints(std::span<const BreakPoint> points) noexcept;

/// A window sampled at N = 1024 grid points (p = k / N, k in [0, N]) plus two guard entries
/// equal to w(1), read with linear interpolation. at() clamps its argument to [0, 1], so any
/// finite or non-finite phase yields a finite in-range value (rule 11 of document 04).
///
/// Thread role: constructors are non-real-time (one std::vector<float> allocation); at() and
/// the statistics are real-time safe.
class WindowTable {
public:
    /// Grid points per unit phase. Storage holds GridPoints + 2 entries.
    static constexpr int GridPoints = 1024;

    /// Tabulates windowValue(type, shape01, .) (non-real-time).
    WindowTable(WindowType type, float shape01);

    /// Tabulates a Breakpoint window. Precondition: validateBreakPoints(points) succeeded
    /// (asserted). Non-real-time.
    explicit WindowTable(std::span<const BreakPoint> points);

    /// Window value at phase01 (clamped to [0, 1]; NaN reads as 0). Real-time safe.
    [[nodiscard]] float at(float phase01) const noexcept
    {
        float ph = phase01 > 0.0f ? phase01 : 0.0f;
        ph = ph < 1.0f ? ph : 1.0f;
        const float x = ph * static_cast<float>(GridPoints);
        const int i = static_cast<int>(x);  // <= GridPoints; reads t[GridPoints + 1] at most
        const float f = x - static_cast<float>(i);
        const float* t = table_.data() + i;
        return t[0] + f * (t[1] - t[0]);
    }

    /// Statistics over the N grid points k in [0, N) (the periodic discrete window), double.
    [[nodiscard]] double sum() const noexcept { return sum_; }
    [[nodiscard]] double sumSquared() const noexcept { return sumSquared_; }
    [[nodiscard]] double mean() const noexcept { return mean_; }
    [[nodiscard]] double rms() const noexcept { return rms_; }

    /// Number of grid points per unit phase (GridPoints).
    [[nodiscard]] std::size_t size() const noexcept { return static_cast<std::size_t>(GridPoints); }

    /// The GridPoints + 2 stored entries.
    [[nodiscard]] const float* data() const noexcept { return table_.data(); }

    /// Bytes allocated by the constructor.
    [[nodiscard]] std::size_t footprintBytes() const noexcept { return table_.capacity() * sizeof(float); }

private:
    WindowTable() = default;
    /// gridValues holds N + 1 doubles (k = 0..N); casts, sets the guards and computes statistics.
    void assign(const double* gridValues);

    std::vector<float> table_;
    double sum_ = 0.0;
    double sumSquared_ = 0.0;
    double mean_ = 0.0;
    double rms_ = 0.0;
};

/// All window tables a product needs, keyed by (type, shape step): 12 types x 16 steps of
/// indices, backed by 102 tables (the six unshaped types share one table across their 16
/// steps; Breakpoint's 16 steps are product-defined slots). Built entirely by the constructor
/// (non-real-time, ~420 KB, ~52k transcendental evaluations) and immutable once handed to the
/// audio thread: a product that edits Breakpoint slots does so on a copy before publishing it
/// (RtExchange) or re-preparing.
///
/// Real-time path: renderers store the std::uint16_t from index() per grain and call table()
/// per sample (one array lookup). get() composes the two for convenience.
class WindowBank {
public:
    static constexpr int ShapeSteps = 16;
    static constexpr int IndexCount = kWindowTypeCount * ShapeSteps;
    static constexpr int TableCount = 6 + 6 * ShapeSteps;  // 102

    /// Builds every table. Non-real-time.
    WindowBank();

    /// Quantises shape01 to a step and packs it with the type: index = type * 16 + step,
    /// step = clamp(int(shape01 * 15 + 0.5), 0, 15) (NaN and out-of-range shapes clamp).
    /// Real-time safe.
    [[nodiscard]] static std::uint16_t index(WindowType type, float shape01) noexcept
    {
        const float scaled = shape01 * static_cast<float>(ShapeSteps - 1) + 0.5f;
        int step = 0;
        if (scaled > 0.0f) {
            step = scaled < static_cast<float>(ShapeSteps - 1) ? static_cast<int>(scaled) : ShapeSteps - 1;
        }
        return static_cast<std::uint16_t>(static_cast<int>(type) * ShapeSteps + step);
    }

    /// The shape value a step stands for: step / 15.
    [[nodiscard]] static float shapeValue(int step) noexcept
    {
        return static_cast<float>(step) / static_cast<float>(ShapeSteps - 1);
    }

    /// Table for an index from index(). Precondition: index < IndexCount. Real-time safe.
    [[nodiscard]] const WindowTable& table(std::uint16_t index) const noexcept KEEL_RT;

    /// table(index(type, shape01)). Real-time safe.
    [[nodiscard]] const WindowTable& get(WindowType type, float shape01) const noexcept
    {
        return table(index(type, shape01));
    }

    /// Replaces Breakpoint slot `step` (0..15) with a validated piecewise-linear window.
    /// Non-real-time (allocates; asserts no keel::testing::RealtimeProbe is active) and only legal before the
    /// bank is handed to the audio thread. On failure returns InvalidArgument and leaves the
    /// previous table intact.
    [[nodiscard]] keel::base::Status setBreakpointWindow(int step, std::span<const BreakPoint> points);

    /// The default content of every Breakpoint slot: a Trapezoid with 10 % ramps.
    [[nodiscard]] static std::span<const BreakPoint> defaultBreakpointWindow() noexcept KEEL_RT;

    /// Bytes allocated by the constructor (tables plus the table array).
    [[nodiscard]] std::size_t footprintBytes() const noexcept KEEL_RT;

private:
    std::vector<WindowTable> tables_;
    std::array<std::uint16_t, static_cast<std::size_t>(IndexCount)> indexToTable_{};
};

/// Mean, over n in [0, hop), of the periodic overlap-add sum sum_m f(w((n - m hop) / length))
/// over all m with 0 <= n - m hop < length, where f is the square when `squared` (WOLA) and the
/// identity otherwise (OLA). Exact identities: Hann with hop = length/2 gives 1.0, hop = length/4
/// gives 2.0, squared with hop = length/4 gives 1.5. Non-real-time (no allocation, but O(length)
/// table reads). Preconditions: length > 0, 0 < hop <= length (returns 0 otherwise).
[[nodiscard]] double overlapAddGain(const WindowTable& table, int length, int hop, bool squared) noexcept;

/// Largest relative deviation, over n in [0, hop), of the overlap-add sum from its mean:
/// max |S(n) - mean| / mean (0 when the mean is 0). Same preconditions as overlapAddGain.
[[nodiscard]] double overlapAddDeviation(const WindowTable& table, int length, int hop, bool squared) noexcept;

}  // namespace keel::dsp
