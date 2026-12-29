#include <keel/dsp/filters.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <type_traits>
#include <vector>

using keel::testing::RealtimeProbe;
using keel::dsp::Biquad;
using keel::dsp::BiquadCoefficients;
using keel::dsp::DcBlocker;
using keel::dsp::OnePole;
using keel::dsp::Svf;
using keel::dsp::SvfCoefficients;
using keel::dsp::SvfOut;
using keel::dsp::SvfState;

namespace {

struct SilentViolations {
    SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
    ~SilentViolations()
    {
        keel::testing::RealtimeProbe::reset();
    }
};

struct SplitMix64 {
    std::uint64_t state;

    constexpr std::uint64_t next() noexcept
    {
        std::uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }

    /// Uniform in [0, 1) from the top 53 bits.
    constexpr double unit() noexcept { return static_cast<double>(next() >> 11) * 0x1p-53; }
    /// Uniform in [-1, 1).
    constexpr double bipolar() noexcept { return unit() * 2.0 - 1.0; }
};

constexpr double kSampleRate = 48000.0;
constexpr double kPi = 3.14159265358979323846;

// Steady-state measurement grid: 4800 analysis samples at 48 kHz put a DFT bin every 10 Hz, so
// every test frequency below is bin-centred and the measured amplitude is exact apart from the
// filter's own rounding. The settle length is a whole number of analysis windows.
constexpr int kAnalyse = 4800;
constexpr int kSettle = 48000;

// ------------------------------------------------------------------------------------------------
// Independent double-precision RBJ cookbook reference, written out from the formulas rather than
// shared with the implementation on purpose.
// ------------------------------------------------------------------------------------------------

struct Reference {
    double b0;
    double b1;
    double b2;
    double a1;
    double a2;
};

enum class Kind { Lowpass, Highpass, Bandpass, Notch, Allpass, Peaking, LowShelf, HighShelf };

[[nodiscard]] double clampRef(double v, double low, double high) noexcept
{
    const double lo = (v > low) ? v : low;
    return (lo < high) ? lo : high;
}

[[nodiscard]] Reference reference(Kind kind, double hz, double q, double sampleRate, double gainDb) noexcept
{
    const double f0 = clampRef(hz, 1.0, 0.49 * sampleRate);
    const double qc = clampRef(q, 0.025, 100.0);
    const double w = 2.0 * kPi * f0 / sampleRate;
    const double cw = std::cos(w);
    const double alpha = std::sin(w) / (2.0 * qc);
    const double amp = std::pow(10.0, clampRef(gainDb, -48.0, 48.0) / 40.0);
    const double sq = 2.0 * std::sqrt(amp) * alpha;

    double b0 = 0.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a0 = 1.0 + alpha;
    double a1 = -2.0 * cw;
    double a2 = 1.0 - alpha;
    switch (kind) {
    case Kind::Lowpass:
        b0 = (1.0 - cw) / 2.0;
        b1 = 1.0 - cw;
        b2 = b0;
        break;
    case Kind::Highpass:
        b0 = (1.0 + cw) / 2.0;
        b1 = -(1.0 + cw);
        b2 = b0;
        break;
    case Kind::Bandpass:
        b0 = alpha;
        b1 = 0.0;
        b2 = -alpha;
        break;
    case Kind::Notch:
        b0 = 1.0;
        b1 = -2.0 * cw;
        b2 = 1.0;
        break;
    case Kind::Allpass:
        b0 = 1.0 - alpha;
        b1 = -2.0 * cw;
        b2 = 1.0 + alpha;
        break;
    case Kind::Peaking:
        b0 = 1.0 + alpha * amp;
        b1 = -2.0 * cw;
        b2 = 1.0 - alpha * amp;
        a0 = 1.0 + alpha / amp;
        a1 = -2.0 * cw;
        a2 = 1.0 - alpha / amp;
        break;
    case Kind::LowShelf:
        b0 = amp * ((amp + 1.0) - (amp - 1.0) * cw + sq);
        b1 = 2.0 * amp * ((amp - 1.0) - (amp + 1.0) * cw);
        b2 = amp * ((amp + 1.0) - (amp - 1.0) * cw - sq);
        a0 = (amp + 1.0) + (amp - 1.0) * cw + sq;
        a1 = -2.0 * ((amp - 1.0) + (amp + 1.0) * cw);
        a2 = (amp + 1.0) + (amp - 1.0) * cw - sq;
        break;
    case Kind::HighShelf:
    default:
        b0 = amp * ((amp + 1.0) + (amp - 1.0) * cw + sq);
        b1 = -2.0 * amp * ((amp - 1.0) + (amp + 1.0) * cw);
        b2 = amp * ((amp + 1.0) + (amp - 1.0) * cw - sq);
        a0 = (amp + 1.0) - (amp - 1.0) * cw + sq;
        a1 = 2.0 * ((amp - 1.0) - (amp + 1.0) * cw);
        a2 = (amp + 1.0) - (amp - 1.0) * cw - sq;
        break;
    }
    return Reference{b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0};
}

[[nodiscard]] BiquadCoefficients design(Kind kind, double hz, double q, double sampleRate, double gainDb) noexcept
{
    switch (kind) {
    case Kind::Lowpass: return BiquadCoefficients::lowpass(hz, q, sampleRate);
    case Kind::Highpass: return BiquadCoefficients::highpass(hz, q, sampleRate);
    case Kind::Bandpass: return BiquadCoefficients::bandpass(hz, q, sampleRate);
    case Kind::Notch: return BiquadCoefficients::notch(hz, q, sampleRate);
    case Kind::Allpass: return BiquadCoefficients::allpass(hz, q, sampleRate);
    case Kind::Peaking: return BiquadCoefficients::peaking(hz, q, sampleRate, gainDb);
    case Kind::LowShelf: return BiquadCoefficients::lowShelf(hz, q, sampleRate, gainDb);
    case Kind::HighShelf:
    default: return BiquadCoefficients::highShelf(hz, q, sampleRate, gainDb);
    }
}

// ------------------------------------------------------------------------------------------------
// Helpers
// ------------------------------------------------------------------------------------------------

/// Drives `filter` with a bin-centred unit sine, discards the transient and returns the
/// steady-state amplitude from the single matching DFT bin (everything in double).
template <class Filter>
[[nodiscard]] double amplitudeAtBin(Filter filter, int bin)
{
    const double w = 2.0 * kPi * static_cast<double>(bin) / static_cast<double>(kAnalyse);
    for (int n = 0; n < kSettle; ++n) {
        static_cast<void>(filter(static_cast<float>(std::sin(w * static_cast<double>(n)))));
    }
    double re = 0.0;
    double im = 0.0;
    for (int n = 0; n < kAnalyse; ++n) {
        const double phase = w * static_cast<double>(n + kSettle);
        const double y = static_cast<double>(filter(static_cast<float>(std::sin(phase))));
        const double a = w * static_cast<double>(n);
        re += y * std::cos(a);
        im -= y * std::sin(a);
    }
    return 2.0 * std::sqrt(re * re + im * im) / static_cast<double>(kAnalyse);
}

/// Bin index of a frequency on the 10 Hz measurement grid.
[[nodiscard]] constexpr int binOf(int hz) noexcept { return hz / 10; }

[[nodiscard]] double decibels(double amplitude) noexcept { return 20.0 * std::log10(amplitude); }

[[nodiscard]] double toDouble(float x) noexcept { return static_cast<double>(x); }

}  // namespace

// Every filter is a value type with no owned memory, so pools can hold arrays of them and copy
// them between structure-of-arrays slots.
static_assert(std::is_trivially_copyable_v<OnePole>);
static_assert(std::is_trivially_copyable_v<BiquadCoefficients>);
static_assert(std::is_trivially_copyable_v<Biquad>);
static_assert(std::is_trivially_copyable_v<SvfCoefficients>);
static_assert(std::is_trivially_copyable_v<SvfState>);
static_assert(std::is_trivially_copyable_v<SvfOut>);
static_assert(std::is_trivially_copyable_v<Svf>);
static_assert(std::is_trivially_copyable_v<DcBlocker>);
static_assert(std::is_nothrow_default_constructible_v<Biquad>);
static_assert(sizeof(BiquadCoefficients) == 5 * sizeof(float));
static_assert(sizeof(SvfCoefficients) == 4 * sizeof(float));
static_assert(sizeof(SvfState) == 2 * sizeof(float));

TEST_CASE("Biquad designers match a double RBJ reference")
{
    // 200 random (type, f0, Q, gain) tuples, all inside and outside the clamp ranges.
    SplitMix64 rng{0xC0FFEEull};
    double worstScaled = 0.0;
    double worstAbsoluteSmall = 0.0;
    for (int i = 0; i < 200; ++i) {
        const auto kind = static_cast<Kind>(rng.next() % 8u);
        const double hz = 0.2 + rng.unit() * 30000.0;   // reaches both clamps
        const double q = 0.01 + rng.unit() * 120.0;     // reaches both clamps
        const double gainDb = -60.0 + rng.unit() * 120.0;  // reaches both clamps

        const BiquadCoefficients got = design(kind, hz, q, kSampleRate, gainDb);
        const Reference want = reference(kind, hz, q, kSampleRate, gainDb);
        const double gotValues[5] = {toDouble(got.b0), toDouble(got.b1), toDouble(got.b2), toDouble(got.a1),
                                     toDouble(got.a2)};
        const double wantValues[5] = {want.b0, want.b1, want.b2, want.a1, want.a2};
        for (int k = 0; k < 5; ++k) {
            REQUIRE(std::isfinite(gotValues[k]));
            const double difference = std::fabs(gotValues[k] - wantValues[k]);
            const double scale = std::fmax(1.0, std::fabs(wantValues[k]));
            worstScaled = std::fmax(worstScaled, difference / scale);
            if (std::fabs(wantValues[k]) <= 1.0) {
                worstAbsoluteSmall = std::fmax(worstAbsoluteSmall, difference);
            }
        }
    }
    // The designer rounds the double formula to float exactly once, so the deviation is bounded
    // by half an ulp of the coefficient. Measured over 2e5 tuples: 2.98e-8 absolute for
    // coefficients of magnitude <= 1, and 5.95e-8 relative for the large shelf coefficients
    // (a +48 dB high shelf at 1 Hz normalises to b0 ~ 251, where 1e-6 absolute is unreachable
    // in float; the critique's flat "1e-6 absolute" only holds for |coefficient| <= 1).
    REQUIRE(worstAbsoluteSmall <= 1.0e-6);
    REQUIRE(worstScaled <= 1.0e-6);
}

TEST_CASE("Biquad designers clamp instead of producing infinities")
{
    // f0 above 0.49 fs, f0 below 1 Hz, Q below 0.025 and gains beyond +-48 dB all clamp.
    const BiquadCoefficients atLimit = BiquadCoefficients::lowpass(0.49 * kSampleRate, 0.7071, kSampleRate);
    const BiquadCoefficients beyond = BiquadCoefficients::lowpass(kSampleRate, 0.7071, kSampleRate);
    REQUIRE(atLimit.b0 == beyond.b0);
    REQUIRE(atLimit.a1 == beyond.a1);
    REQUIRE(atLimit.a2 == beyond.a2);

    const BiquadCoefficients lowest = BiquadCoefficients::highpass(1.0, 4.0, kSampleRate);
    REQUIRE(BiquadCoefficients::highpass(0.0, 4.0, kSampleRate).b0 == lowest.b0);
    REQUIRE(BiquadCoefficients::highpass(-1000.0, 4.0, kSampleRate).b0 == lowest.b0);

    const BiquadCoefficients minQ = BiquadCoefficients::bandpass(1000.0, 0.025, kSampleRate);
    REQUIRE(BiquadCoefficients::bandpass(1000.0, 0.0, kSampleRate).b0 == minQ.b0);
    REQUIRE(BiquadCoefficients::bandpass(1000.0, -5.0, kSampleRate).b0 == minQ.b0);

    const BiquadCoefficients maxGain = BiquadCoefficients::peaking(1000.0, 1.0, kSampleRate, 48.0);
    REQUIRE(BiquadCoefficients::peaking(1000.0, 1.0, kSampleRate, 400.0).b0 == maxGain.b0);

    // NaN inputs land on the lower clamp; no coefficient is ever non-finite.
    const float notANumber = std::numeric_limits<float>::quiet_NaN();
    const auto nanD = static_cast<double>(notANumber);
    const Kind kinds[8] = {Kind::Lowpass, Kind::Highpass, Kind::Bandpass,  Kind::Notch,
                           Kind::Allpass, Kind::Peaking,  Kind::LowShelf, Kind::HighShelf};
    for (Kind kind : kinds) {
        const BiquadCoefficients extreme = design(kind, kSampleRate * 4.0, 1.0e9, kSampleRate, 1.0e9);
        const BiquadCoefficients nanCoefficients = design(kind, nanD, nanD, kSampleRate, nanD);
        for (const BiquadCoefficients& c : {extreme, nanCoefficients}) {
            REQUIRE(std::isfinite(c.b0));
            REQUIRE(std::isfinite(c.b1));
            REQUIRE(std::isfinite(c.b2));
            REQUIRE(std::isfinite(c.a1));
            REQUIRE(std::isfinite(c.a2));
        }
    }
}

TEST_CASE("Biquad steady-state responses match the analytic design targets")
{
    const double q = 1.0 / std::sqrt(2.0);

    // Lowpass: the RBJ design is the prewarped bilinear transform of 1/(s^2 + s/Q + 1), whose
    // magnitude at the cutoff is exactly Q, i.e. -3.0103 dB for Q = 1/sqrt(2).
    {
        Biquad filter;
        filter.setCoefficients(BiquadCoefficients::lowpass(1000.0, q, kSampleRate));
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x); }, binOf(1000)));
        REQUIRE(std::fabs(gain + 3.0103) <= 0.05);  // measured -3.010296 dB
    }

    // Lowpass DC gain. The exact value is 1, but 1 + a1 + a2 cancels in float: the measured
    // error at f0 = 1 kHz is 5.4e-5 dB and is set by a single-ulp rounding of a1 and a2, so it
    // moves with the platform's cos()/sin(). The critique's 1e-4 dB is not portable; 1e-3 is.
    {
        Biquad filter;
        filter.setCoefficients(BiquadCoefficients::lowpass(1000.0, q, kSampleRate));
        double y = 0.0;
        for (int n = 0; n < 200000; ++n) {
            y = toDouble(filter.tick(1.0f));
        }
        REQUIRE(std::fabs(decibels(std::fabs(y))) <= 1.0e-3);
    }

    // Highpass: flat well above the corner, and no DC through it.
    {
        Biquad filter;
        filter.setCoefficients(BiquadCoefficients::highpass(1000.0, q, kSampleRate));
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x); }, binOf(12000)));
        REQUIRE(std::fabs(gain) <= 0.1);  // measured -8.1e-5 dB

        Biquad dc;
        dc.setCoefficients(BiquadCoefficients::highpass(1000.0, q, kSampleRate));
        double worst = 0.0;
        for (int n = 0; n < 200000; ++n) {
            const double y = toDouble(dc.tick(1.0f));
            if (n > 100000) {
                worst = std::fmax(worst, std::fabs(y));
            }
        }
        // b0 + b1 + b2 is exactly 0 in float, but the recursion's own rounding is amplified by
        // 1/(1 + a1 + a2) ~ 64: measured 1.13e-6, so 1e-6 is a hair too tight.
        REQUIRE(worst <= 1.0e-5);
    }

    // Peaking: the magnitude at the centre frequency is exactly the requested gain.
    {
        Biquad filter;
        filter.setCoefficients(BiquadCoefficients::peaking(1000.0, 1.0, kSampleRate, 12.0));
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x); }, binOf(1000)));
        REQUIRE(std::fabs(gain - 12.0) <= 0.05);  // measured 12.000004 dB
    }

    // Notch: a true null at the centre frequency, limited only by coefficient rounding.
    {
        Biquad filter;
        filter.setCoefficients(BiquadCoefficients::notch(1000.0, q, kSampleRate));
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x); }, binOf(1000)));
        REQUIRE(gain < -60.0);  // measured -117.3 dB
    }

    // Allpass: flat magnitude everywhere.
    {
        const int bins[3] = {binOf(100), binOf(1000), binOf(10000)};
        for (int bin : bins) {
            Biquad filter;
            filter.setCoefficients(BiquadCoefficients::allpass(1000.0, q, kSampleRate));
            const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x); }, bin));
            REQUIRE(std::fabs(gain) <= 0.01);  // measured <= 5e-6 dB
        }
    }

    // Shelves reach their asymptotic gains.
    {
        Biquad low;
        low.setCoefficients(BiquadCoefficients::lowShelf(1000.0, 0.7071, kSampleRate, 12.0));
        REQUIRE(std::fabs(decibels(amplitudeAtBin([&](float x) { return low.tick(x); }, binOf(50))) - 12.0) <= 0.2);
        Biquad high;
        high.setCoefficients(BiquadCoefficients::highShelf(1000.0, 0.7071, kSampleRate, -12.0));
        REQUIRE(std::fabs(decibels(amplitudeAtBin([&](float x) { return high.tick(x); }, binOf(16000))) + 12.0) <= 0.2);
    }
}

TEST_CASE("Biquad stays finite under extreme designs and coefficient hopping")
{
    // A 1 Hz Q = 100 lowpass at 192 kHz: poles at radius 0.99999985 in float, the worst case
    // the clamps allow. White noise through it must stay finite and small.
    {
        SplitMix64 rng{0x51AB1Eull};
        Biquad filter;
        filter.setCoefficients(BiquadCoefficients::lowpass(1.0, 100.0, 192000.0));
        double peak = 0.0;
        bool finite = true;
        for (int n = 0; n < 1000000; ++n) {
            const float y = filter.tick(static_cast<float>(rng.bipolar()));
            finite = finite && std::isfinite(y);
            peak = std::fmax(peak, std::fabs(toDouble(y)));
        }
        REQUIRE(finite);
        REQUIRE(peak <= 200.0);  // measured 0.0037
        REQUIRE(std::isfinite(toDouble(filter.state1())));
        REQUIRE(std::isfinite(toDouble(filter.state2())));
    }

    // Coefficients replaced every 32 samples between musically reasonable designs: bounded.
    {
        SplitMix64 rng{0x40FF11ull};
        Biquad filter;
        double peak = 0.0;
        bool finite = true;
        for (int n = 0; n < 1000000; ++n) {
            if (n % 32 == 0) {
                const auto kind = static_cast<Kind>(rng.next() % 8u);
                filter.setCoefficients(design(kind, 20.0 + rng.unit() * 19980.0, 0.2 + rng.unit() * 9.8, kSampleRate,
                                              -24.0 + rng.unit() * 48.0));
            }
            const float y = filter.tick(static_cast<float>(rng.bipolar()));
            finite = finite && std::isfinite(y);
            peak = std::fmax(peak, std::fabs(toDouble(y)));
        }
        REQUIRE(finite);
        REQUIRE(peak <= 1.0e4);  // measured 855 .. 1555 across four seeds
    }

    // The same with the full clamp range (1 Hz, Q up to 100, +-48 dB shelves). Re-interpreting
    // stored state under a wildly different resonant design compounds: this is finite but NOT
    // bounded by any useful constant (measured peaks 2.6e26 .. 4.4e35 over 1e6 samples), so the
    // guarantee here is finiteness only. Products modulating a biquad this hard must ramp the
    // coefficients or use the SVF.
    {
        SplitMix64 rng{0xBADBEEFull};
        Biquad filter;
        bool finite = true;
        for (int n = 0; n < 1000000; ++n) {
            if (n % 32 == 0) {
                const auto kind = static_cast<Kind>(rng.next() % 8u);
                filter.setCoefficients(design(kind, 0.5 + rng.unit() * 24000.0, 0.02 + rng.unit() * 110.0, kSampleRate,
                                              -60.0 + rng.unit() * 120.0));
            }
            finite = finite && std::isfinite(filter.tick(static_cast<float>(rng.bipolar())));
        }
        REQUIRE(finite);
        REQUIRE(std::isfinite(toDouble(filter.state1())));
        REQUIRE(std::isfinite(toDouble(filter.state2())));
    }
}

namespace {

// ------------------------------------------------------------------------------------------------
// One corner hop, measured: what filters.hpp says about a Biquad whose coefficients are replaced
// between two samples rests on the numbers the next test case prints.
// ------------------------------------------------------------------------------------------------

/// The canonical direct form II, written here only as the comparison the Biquad's documentation
/// makes: one state line holding the input filtered by the poles alone, which the zeros then read.
struct DirectFormII {
    BiquadCoefficients c{};
    float w1 = 0.0f;
    float w2 = 0.0f;

    [[nodiscard]] float tick(float x) noexcept
    {
        const float w = x - c.a1 * w1 - c.a2 * w2;
        const float y = c.b0 * w + c.b1 * w1 + c.b2 * w2;
        w2 = w1;
        w1 = w;
        return y;
    }
};

enum class Form { Tdf2, Svf, DirectFormII };

/// What the output did from the hop on: its largest magnitude and its lowest value.
struct HopReading {
    double peak = 0.0;
    double lowest = std::numeric_limits<double>::infinity();
};

/// Runs one filter of `form` designed at `from` Hz over `input`, re-designs it at `to` Hz before
/// sample `hopAt` - between two samples, the state kept, as the Biquad's contract allows - and
/// reads the `after` samples from the hop on. `from == to` is the settled filter over the same
/// samples, which is what a hop is compared with.
template <class Input>
[[nodiscard]] HopReading hopReading(Form form, bool highpass, double from, double to, double q, int hopAt, int after,
                                    const Input& input)
{
    Biquad transposed;
    DirectFormII canonical;
    Svf svf;
    const auto design = [&](double hz) {
        const BiquadCoefficients c = highpass ? BiquadCoefficients::highpass(hz, q, kSampleRate)
                                              : BiquadCoefficients::lowpass(hz, q, kSampleRate);
        transposed.setCoefficients(c);
        canonical.c = c;
        svf.set(hz, q, kSampleRate);
    };
    const auto tick = [&](float x) {
        switch (form) {
        case Form::Tdf2: return transposed.tick(x);
        case Form::DirectFormII: return canonical.tick(x);
        case Form::Svf:
        default: {
            const SvfOut out = svf.tick(x);
            return highpass ? out.hp : out.lp;
        }
        }
    };
    design(from);
    HopReading reading;
    for (int n = 0; n < hopAt + after; ++n) {
        if (n == hopAt) {
            design(to);
        }
        const double y = toDouble(tick(input(n)));
        if (n >= hopAt) {
            reading.peak = std::fmax(reading.peak, std::fabs(y));
            reading.lowest = std::fmin(reading.lowest, y);
        }
    }
    return reading;
}

/// The worst of 16 hop instants on white noise (+-0.5), for `form`, and the largest peak either
/// SETTLED filter reaches over the same samples at any of those instants.
struct NoiseHop {
    double hopped = 0.0;
    double settled = 0.0;
};

[[nodiscard]] NoiseHop noiseHop(Form form, bool highpass, double from, double to, double q)
{
    constexpr int kAfter = 16384;
    constexpr int kInstants = 16;
    std::vector<float> noise(8192 + 131 * kInstants + kAfter);
    SplitMix64 rng{0x4F9Aull};
    for (float& x : noise) {
        x = static_cast<float>(0.5 * rng.bipolar());
    }
    const auto input = [&](int n) { return noise[static_cast<std::size_t>(n)]; };
    NoiseHop worst;
    for (int instant = 0; instant < kInstants; ++instant) {
        const int hopAt = 8192 + 131 * instant;
        worst.hopped = std::fmax(worst.hopped, hopReading(form, highpass, from, to, q, hopAt, kAfter, input).peak);
        worst.settled = std::fmax(worst.settled, hopReading(form, highpass, from, from, q, hopAt, kAfter, input).peak);
        worst.settled = std::fmax(worst.settled, hopReading(form, highpass, to, to, q, hopAt, kAfter, input).peak);
    }
    return worst;
}

}  // namespace

TEST_CASE("A Biquad corner hop leaves a transient that the Svf does not")
{
    constexpr double kButterworth = 0.7071;
    constexpr int kSettleAt = 8192;
    constexpr int kAfter = 16384;
    const auto dc = [](int) { return 0.5f; };

    // Downward lowpass hops on DC, from a corner settled at 8 kHz. Every settled filter here outputs
    // exactly the input, 0.5, so the reading is the transient and nothing else.
    const double downTo[3] = {1000.0, 100.0, 20.0};
    double tdf2Down[3] = {};
    double svfDown[3] = {};
    for (int i = 0; i < 3; ++i) {
        const HopReading tdf2 = hopReading(Form::Tdf2, false, 8000.0, downTo[i], kButterworth, kSettleAt, kAfter, dc);
        const HopReading svf = hopReading(Form::Svf, false, 8000.0, downTo[i], kButterworth, kSettleAt, kAfter, dc);
        const HopReading canonical =
            hopReading(Form::DirectFormII, false, 8000.0, downTo[i], kButterworth, kSettleAt, kAfter, dc);
        std::printf("    lowpass Q 0.7071 on DC 0.5, corner hop 8000 -> %.0f Hz: peak TDF2 %.4g (%+.1f dB), direct form "
                    "II %.4g, Svf %.4g\n",
                    downTo[i], tdf2.peak, decibels(tdf2.peak / 0.5), canonical.peak, svf.peak);
        tdf2Down[i] = tdf2.peak;
        svfDown[i] = svf.peak;
    }

    // The same hop upward: the peak stays put, but the output dips for a sample.
    const HopReading upTdf2 = hopReading(Form::Tdf2, false, 100.0, 8000.0, kButterworth, kSettleAt, kAfter, dc);
    const HopReading upSvf = hopReading(Form::Svf, false, 100.0, 8000.0, kButterworth, kSettleAt, kAfter, dc);
    const HopReading upCanonical =
        hopReading(Form::DirectFormII, false, 100.0, 8000.0, kButterworth, kSettleAt, kAfter, dc);
    std::printf("    lowpass Q 0.7071 on DC 0.5, corner hop 100 -> 8000 Hz: TDF2 peak %.4g, lowest %.4g; direct form "
                "II peak %.4g; Svf peak %.4g, lowest %.4g\n",
                upTdf2.peak, upTdf2.lowest, upCanonical.peak, upSvf.peak, upSvf.lowest);

    // Q, on the same noise at both Qs, and a highpass, to show that the direction and not the
    // response decides it. Each against the largest peak either settled filter reaches.
    const NoiseHop plainTdf2 = noiseHop(Form::Tdf2, false, 8000.0, 20.0, kButterworth);
    const NoiseHop plainSvf = noiseHop(Form::Svf, false, 8000.0, 20.0, kButterworth);
    const NoiseHop resonantTdf2 = noiseHop(Form::Tdf2, false, 8000.0, 20.0, 10.0);
    const NoiseHop resonantSvf = noiseHop(Form::Svf, false, 8000.0, 20.0, 10.0);
    const NoiseHop highTdf2 = noiseHop(Form::Tdf2, true, 8000.0, 100.0, kButterworth);
    const NoiseHop highSvf = noiseHop(Form::Svf, true, 8000.0, 100.0, kButterworth);
    const auto show = [](const char* what, const NoiseHop& tdf2, const NoiseHop& svf) {
        std::printf("    %s, worst of 16 instants: TDF2 %.4g (%+.1f dB over settled %.4g), Svf %.4g (%+.1f dB over "
                    "settled %.4g)\n",
                    what, tdf2.hopped, decibels(tdf2.hopped / tdf2.settled), tdf2.settled, svf.hopped,
                    decibels(svf.hopped / svf.settled), svf.settled);
    };
    show("lowpass Q 0.7071 on noise +-0.5, corner hop 8000 -> 20 Hz", plainTdf2, plainSvf);
    show("lowpass Q 10 on noise +-0.5, corner hop 8000 -> 20 Hz", resonantTdf2, resonantSvf);
    show("highpass Q 0.7071 on noise +-0.5, corner hop 8000 -> 100 Hz", highTdf2, highSvf);

    // THE SVF, which filters.hpp recommends for a corner that moves in steps, is what this guards.
    // It holds DC exactly through every lowpass hop, both ways. On noise it may overshoot what it
    // does settled, and 6 dB is derived from both sides: its worst reads +3.9 dB (the highpass),
    // the Biquad's least +22.1 dB on the same hops.
    for (int i = 0; i < 3; ++i) {
        REQUIRE(std::fabs(svfDown[i] - 0.5) <= 1.0e-3);
    }
    REQUIRE(std::fabs(upSvf.peak - 0.5) <= 1.0e-3);
    REQUIRE(std::fabs(upSvf.lowest - 0.5) <= 1.0e-3);
    REQUIRE(plainSvf.hopped <= 2.0 * plainSvf.settled);
    REQUIRE(resonantSvf.hopped <= 2.0 * resonantSvf.settled);
    REQUIRE(highSvf.hopped <= 2.0 * highSvf.settled);

    // TDF2 against the canonical direct form, the one comparison the header makes: on the upward
    // hop that form multiplies its state by the new zeros (1544 here) and TDF2 keeps its peak
    // (0.578). This bound is a GUARD - a rewrite into the canonical form fails it by three orders
    // of magnitude, and the random-hop case above cannot see that - and the check on the canonical
    // form proves the comparison is live.
    REQUIRE(upTdf2.peak <= 1.0);
    REQUIRE(upCanonical.peak >= 100.0);

    // The rest is a RECORD of a known weakness rather than a guard: what filters.hpp tells a product
    // about the Biquad under a hop. If a change to the Biquad makes one of these fail, the header's
    // wording is what has gone stale, and it is corrected from the numbers printed above.
    REQUIRE(tdf2Down[1] >= 5.0);                                             // 13.5 from DC 0.5, 8000 -> 100 Hz
    REQUIRE(tdf2Down[0] < tdf2Down[1]);                                      // and the lower the new corner,
    REQUIRE(tdf2Down[1] < tdf2Down[2]);                                      // the larger the transient
    REQUIRE(resonantTdf2.hopped / resonantTdf2.settled > plainTdf2.hopped / plainTdf2.settled);  // and the Q
    REQUIRE(highTdf2.hopped >= 4.0 * highTdf2.settled);                      // a highpass too, +22.1 dB
    REQUIRE(upTdf2.lowest <= 0.25);                                          // the upward dip, 0.0999 from 0.5
}

TEST_CASE("Biquad reset clears the state and replays identically")
{
    Biquad filter;
    filter.setCoefficients(BiquadCoefficients::lowpass(2000.0, 1.5, kSampleRate));
    SplitMix64 rng{0x8EEFull};
    std::vector<float> input(2000);
    for (float& x : input) {
        x = static_cast<float>(rng.bipolar());
    }

    std::vector<float> first(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        first[i] = filter.tick(input[i]);
    }
    REQUIRE(filter.state1() != 0.0f);
    filter.reset();
    REQUIRE(filter.state1() == 0.0f);
    REQUIRE(filter.state2() == 0.0f);
    REQUIRE(filter.coefficients().b0 == BiquadCoefficients::lowpass(2000.0, 1.5, kSampleRate).b0);

    bool identical = true;
    for (std::size_t i = 0; i < input.size(); ++i) {
        identical = identical && (filter.tick(input[i]) == first[i]);
    }
    REQUIRE(identical);
}

TEST_CASE("Svf identities hold for every sample")
{
    SplitMix64 rng{0x5F2ull};
    double worstSum = 0.0;
    double worstPeak = 0.0;
    double worstNotch = 0.0;
    for (int designIndex = 0; designIndex < 200; ++designIndex) {
        const SvfCoefficients c = SvfCoefficients::make(rng.unit() * 24000.0, 0.02 + rng.unit() * 110.0, kSampleRate);
        SvfState s{};
        for (int n = 0; n < 2000; ++n) {
            const auto x = static_cast<float>(rng.bipolar());
            const SvfOut out = svfTick(c, s, x);
            worstSum = std::fmax(worstSum, std::fabs(toDouble(out.hp + c.k * out.bp + out.lp) - toDouble(x)));
            worstPeak = std::fmax(worstPeak, std::fabs(toDouble(keel::dsp::svfPeak(out)) -
                                                      (toDouble(out.lp) - toDouble(out.hp))));
            worstNotch = std::fmax(worstNotch, std::fabs(toDouble(keel::dsp::svfNotch(c, out, x)) -
                                                         (toDouble(x) - toDouble(c.k) * toDouble(out.bp))));
        }
    }
    // The helpers evaluate their identity in float, the check in double, so the residual is
    // one float rounding. Measured over 200 designs: sum 9.5e-7, peak 1.2e-7, notch 6.0e-8.
    REQUIRE(worstSum <= 1.0e-5);
    REQUIRE(worstPeak <= 1.0e-5);
    REQUIRE(worstNotch <= 1.0e-5);
}

TEST_CASE("Svf responses match the analytic targets")
{
    const double q = 1.0 / std::sqrt(2.0);
    {
        Svf filter;
        filter.set(1000.0, q, kSampleRate);
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x).lp; }, binOf(1000)));
        REQUIRE(std::fabs(gain + 3.0103) <= 0.05);  // measured -3.010303 dB
    }
    {
        Svf filter;
        filter.set(1000.0, q, kSampleRate);
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x).bp; }, binOf(1000)));
        REQUIRE(std::fabs(gain + 3.0103) <= 0.05);  // measured -3.010304 dB
    }
    {
        Svf filter;
        filter.set(1000.0, q, kSampleRate);
        const double gain = decibels(amplitudeAtBin([&](float x) { return filter.tick(x).hp; }, binOf(10000)));
        REQUIRE(std::fabs(gain) <= 0.1);
    }

    // Impulse response energy of the low-pass against a double-precision reference of the same
    // difference equations at fc = 0.25 fs, Q = 1/sqrt(2).
    {
        const double fc = 0.25 * kSampleRate;
        const SvfCoefficients c = SvfCoefficients::make(fc, q, kSampleRate);
        SvfState s{};
        const double g = std::tan(kPi * fc / kSampleRate);
        const double k = 1.0 / q;
        const double a1 = 1.0 / (1.0 + g * (g + k));
        const double a2 = g * a1;
        const double a3 = g * a2;
        double ic1 = 0.0;
        double ic2 = 0.0;
        double floatEnergy = 0.0;
        double doubleEnergy = 0.0;
        for (int n = 0; n < 4096; ++n) {
            const float x = (n == 0) ? 1.0f : 0.0f;
            const SvfOut out = svfTick(c, s, x);
            floatEnergy += toDouble(out.lp) * toDouble(out.lp);

            const double v0 = (n == 0) ? 1.0 : 0.0;
            const double v3 = v0 - ic2;
            const double v1 = a1 * ic1 + a2 * v3;
            const double v2 = ic2 + a2 * ic1 + a3 * v3;
            ic1 = 2.0 * v1 - ic1;
            ic2 = 2.0 * v2 - ic2;
            doubleEnergy += v2 * v2;
        }
        REQUIRE(doubleEnergy > 0.0);
        REQUIRE(std::fabs(floatEnergy - doubleEnergy) / doubleEnergy <= 1.0e-4);  // measured 8.7e-8
    }
}

TEST_CASE("Svf stays bounded at the extremes of its clamp range")
{
    SplitMix64 rng{0x57AB1Eull};
    const double cutoffs[3] = {0.0, 0.49 * kSampleRate, -1000.0};
    for (double cutoff : cutoffs) {
        Svf filter;
        filter.set(cutoff, 100.0, kSampleRate);
        double peak = 0.0;
        bool finite = true;
        for (int n = 0; n < 500000; ++n) {
            const SvfOut out = filter.tick(static_cast<float>(rng.bipolar()));
            finite = finite && std::isfinite(out.lp) && std::isfinite(out.bp) && std::isfinite(out.hp);
            peak = std::fmax(peak, std::fabs(toDouble(out.lp)) + std::fabs(toDouble(out.bp)) +
                                       std::fabs(toDouble(out.hp)));
        }
        REQUIRE(finite);
        REQUIRE(peak <= 200.0);  // measured 10.6 at 0.49 fs, 1.0 at 0 Hz
    }

    // A zero cutoff is the pass-through limit: lp and bp stay at zero, hp is the input.
    Svf frozen;
    frozen.set(0.0, 0.7071, kSampleRate);
    const SvfOut out = frozen.tick(0.75f);
    REQUIRE(out.lp == 0.0f);
    REQUIRE(out.bp == 0.0f);
    REQUIRE(std::fabs(toDouble(out.hp) - 0.75) < 1.0e-6);

    // reset() clears the integrators and the filter replays identically.
    Svf filter;
    filter.set(3000.0, 2.0, kSampleRate);
    float first = 0.0f;
    for (int n = 0; n < 500; ++n) {
        first = filter.tick(static_cast<float>((n % 37) - 18) * 0.05f).lp;
    }
    REQUIRE(filter.state().ic1eq != 0.0f);
    filter.reset();
    REQUIRE(filter.state().ic1eq == 0.0f);
    REQUIRE(filter.state().ic2eq == 0.0f);
    float again = 0.0f;
    for (int n = 0; n < 500; ++n) {
        again = filter.tick(static_cast<float>((n % 37) - 18) * 0.05f).lp;
    }
    REQUIRE(again == first);
}

TEST_CASE("OnePole performs a single state update and returns both outputs")
{
    OnePole filter;
    filter.set(2000.0f, kSampleRate);

    // lp + hp reconstructs the input, and a second call with the same input differs from the
    // first: tick() is a state update, not a query.
    const OnePole::Out a = filter.tick(0.5f);
    const OnePole::Out b = filter.tick(0.5f);
    REQUIRE(a.lp != b.lp);
    REQUIRE(b.lp > a.lp);

    SplitMix64 rng{0x1B0DEull};
    double worst = 0.0;
    for (int n = 0; n < 200000; ++n) {
        const auto x = static_cast<float>(rng.bipolar());
        const OnePole::Out out = filter.tick(x);
        worst = std::fmax(worst, std::fabs(toDouble(out.lp) + toDouble(out.hp) - toDouble(x)));
    }
    REQUIRE(worst <= 1.0e-6);  // measured 6.0e-8
}

TEST_CASE("OnePole is -3 dB at its cutoff")
{
    const int cutoffs[3] = {100, 1000, 10000};
    for (int hz : cutoffs) {
        OnePole low;
        low.set(static_cast<float>(hz), kSampleRate);
        const double lowGain = decibels(amplitudeAtBin([&](float x) { return low.tick(x).lp; }, binOf(hz)));
        REQUIRE(std::fabs(lowGain + 3.0103) <= 0.05);  // measured -3.0103 dB at all three

        OnePole high;
        high.set(static_cast<float>(hz), kSampleRate);
        const double highGain = decibels(amplitudeAtBin([&](float x) { return high.tick(x).hp; }, binOf(hz)));
        REQUIRE(std::fabs(highGain + 3.0103) <= 0.05);
    }
}

TEST_CASE("OnePole cutoff extremes are safe")
{
    // A zero cutoff freezes the state: lp holds its value and hp tracks the input around it.
    OnePole filter;
    filter.set(1000.0f, kSampleRate);
    for (int n = 0; n < 1000; ++n) {
        static_cast<void>(filter.tick(1.0f));
    }
    const float frozen = filter.state();
    REQUIRE(frozen > 0.99f);

    filter.set(0.0f, kSampleRate);
    REQUIRE(filter.coefficient() == 0.0f);
    const OnePole::Out first = filter.tick(-3.0f);
    const OnePole::Out second = filter.tick(7.0f);
    REQUIRE(first.lp == frozen);
    REQUIRE(second.lp == frozen);
    REQUIRE(filter.state() == frozen);
    REQUIRE(std::fabs(toDouble(second.hp) - (7.0 - toDouble(frozen))) < 1.0e-6);

    // Negative and NaN cutoffs clamp to zero, the top of the range stays finite.
    OnePole negative;
    negative.set(-1000.0f, kSampleRate);
    REQUIRE(negative.coefficient() == 0.0f);
    OnePole nanCutoff;
    nanCutoff.set(std::numeric_limits<float>::quiet_NaN(), kSampleRate);
    REQUIRE(nanCutoff.coefficient() == 0.0f);

    OnePole top;
    top.set(static_cast<float>(kSampleRate), kSampleRate);  // clamps to 0.49 fs
    REQUIRE(std::isfinite(toDouble(top.coefficient())));
    REQUIRE(top.coefficient() < 1.0f);
    SplitMix64 rng{0x70B1ull};
    double peak = 0.0;
    for (int n = 0; n < 200000; ++n) {
        const OnePole::Out out = top.tick(static_cast<float>(rng.bipolar()));
        REQUIRE(std::isfinite(out.lp));
        peak = std::fmax(peak, std::fabs(toDouble(out.lp)) + std::fabs(toDouble(out.hp)));
    }
    REQUIRE(peak <= 10.0);  // measured 1.61

    top.reset();
    REQUIRE(top.state() == 0.0f);
}

TEST_CASE("DcBlocker removes DC and passes the audio band")
{
    DcBlocker filter;
    filter.configure(kSampleRate);
    REQUIRE(std::fabs(toDouble(filter.pole()) - std::exp(-2.0 * kPi * 10.0 / kSampleRate)) < 1.0e-7);

    // A unit DC step decays as R^n. exp(-5) = 6.7e-3, so the critique's "|y| < 1e-3 within
    // 5 tau" is arithmetically impossible; 1e-3 is reached just after 7 tau (measured 9.1e-4).
    const int fiveTau = static_cast<int>(5.0 / (2.0 * kPi * 10.0) * kSampleRate);
    const int sevenTau = static_cast<int>(7.0 / (2.0 * kPi * 10.0) * kSampleRate);
    double atFive = 1.0;
    double atSeven = 1.0;
    for (int n = 0; n <= sevenTau; ++n) {
        const double y = toDouble(filter.tick(1.0f));
        if (n == 0) {
            REQUIRE(std::fabs(y - 1.0) < 1.0e-6);  // no history: the first output is the input
        }
        if (n == fiveTau) {
            atFive = y;
        }
        if (n == sevenTau) {
            atSeven = y;
        }
    }
    REQUIRE(std::fabs(atFive) < 1.0e-2);   // measured 6.74e-3
    REQUIRE(std::fabs(atSeven) < 1.0e-3);  // measured 9.13e-4

    // Passband: the unnormalised difference equation has a slight lift (its Nyquist gain is
    // 2/(1 + R) = +0.0057 dB), so 1 kHz measures +0.0053 dB.
    DcBlocker passband;
    passband.configure(kSampleRate);
    const double gain = decibels(amplitudeAtBin([&](float x) { return passband.tick(x); }, binOf(1000)));
    REQUIRE(std::fabs(gain) <= 0.01);

    // reset() clears the history, so the next first output is the input again.
    passband.reset();
    REQUIRE(passband.inputState() == 0.0f);
    REQUIRE(passband.outputState() == 0.0f);
    REQUIRE(std::fabs(toDouble(passband.tick(0.25f)) - 0.25) < 1.0e-6);
}

TEST_CASE("DcBlocker leaves no denormal state after a long silence")
{
    // This is the filter kAntiDenormal on the input cannot save: with a constant input the
    // difference x - x1 is zero and y1 decays geometrically. Without the explicit flush the
    // state sticks at 5.4e-43 forever (R * y1 rounds back to y1 once the denormal spacing
    // dominates), leaving every later sample in denormal arithmetic.
    DcBlocker filter;
    filter.configure(kSampleRate);
    for (int n = 0; n < 4800; ++n) {
        static_cast<void>(filter.tick(1.0f));
    }
    for (int n = 0; n < 480000; ++n) {  // 10 s of silence
        static_cast<void>(filter.tick(0.0f));
    }
    REQUIRE(filter.outputState() == 0.0f);  // measured: reaches exactly 0 after 1.39 s
    REQUIRE(filter.inputState() == keel::dsp::flushDenormal(filter.inputState()));
    REQUIRE(filter.tick(0.0f) == 0.0f);
}

TEST_CASE("Filter tick paths are real-time safe")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }

    OnePole onePole;
    Biquad biquad;
    Svf svf;
    SvfCoefficients poolCoefficients{};
    SvfState poolState{};
    DcBlocker dcBlocker;
    double checksum = 0.0;
    {
        keel::testing::RealtimeProbe scope;
        onePole.set(1200.0f, kSampleRate);
        biquad.setCoefficients(BiquadCoefficients::lowpass(1200.0, 0.8, kSampleRate));
        svf.set(1200.0, 0.8, kSampleRate);
        poolCoefficients = SvfCoefficients::make(1200.0, 0.8, kSampleRate);
        dcBlocker.configure(kSampleRate);

        SplitMix64 rng{0x27ull};
        for (int n = 0; n < 200000; ++n) {
            // Re-designing on the audio thread is part of the contract (per grain, per tick).
            if (n % 1024 == 0) {
                const auto kind = static_cast<Kind>(rng.next() % 8u);
                biquad.setCoefficients(design(kind, 100.0 + rng.unit() * 8000.0, 0.5 + rng.unit() * 4.0, kSampleRate,
                                              -12.0 + rng.unit() * 24.0));
                onePole.set(static_cast<float>(100.0 + rng.unit() * 8000.0), kSampleRate);
                svf.set(100.0 + rng.unit() * 8000.0, 0.5 + rng.unit() * 4.0, kSampleRate);
                poolCoefficients = SvfCoefficients::make(100.0 + rng.unit() * 8000.0, 1.0, kSampleRate);
                dcBlocker.configure(20.0f, kSampleRate);
            }
            const auto x = static_cast<float>(rng.bipolar());
            const OnePole::Out one = onePole.tick(x);
            checksum += toDouble(one.lp) + toDouble(one.hp);
            checksum += toDouble(biquad.tick(x));
            const SvfOut svfOutputs = svf.tick(x);
            checksum += toDouble(svfOutputs.lp) + toDouble(svfOutputs.bp) + toDouble(svfOutputs.hp);
            const SvfOut pooled = svfTick(poolCoefficients, poolState, x);
            checksum += toDouble(keel::dsp::svfPeak(pooled));
            checksum += toDouble(keel::dsp::svfNotch(poolCoefficients, pooled, x));
            checksum += toDouble(keel::dsp::svfAllpass(poolCoefficients, pooled, x));
            checksum += toDouble(dcBlocker.tick(x));
        }
        onePole.reset();
        biquad.reset();
        svf.reset();
        dcBlocker.reset();
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() == 0);
    REQUIRE(std::isfinite(checksum));
}

TEST_CASE("The allocation guard observes the filters translation unit")
{
    SilentViolations silent;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    {
        keel::testing::RealtimeProbe scope;
        std::vector<int> grows;
        grows.resize(64);
    }
    REQUIRE(keel::testing::RealtimeProbe::violations() >= 1);
}
