#include <keel/dsp/adaa_clipper.hpp>
#include <keel/dsp/adaa_waveshaper.hpp>
#include <keel/testing/realtime_check.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <vector>

using namespace keel;
namespace {
constexpr dsp::CurvePoint hard[] = {{-1, -1}, {1, 1}};
constexpr dsp::CurvePoint folding[] = {{-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}};
constexpr dsp::CurvePoint asymmetric[] = {{-2, -.7}, {-.4, -.3}, {0, 0}, {.2, .6}, {1, .9}};

double direct(std::span<const dsp::CurvePoint> points, double x) {
    if (x <= points.front().input) {
        return points.front().output;
    }
    for (size_t i = 1; i < points.size(); ++i) {
        if (x <= points[i].input) {
            const auto a = points[i - 1], b = points[i];
            return a.output + (b.output - a.output) * ((x - a.input) / (b.input - a.input));
        }
    }
    return points.back().output;
}

// Independent integration in time: split [0,1] at crossings, then midpoint integration is
// exact for each linear piece. No segment-area tree, binary search, stored reciprocals or F.
double reference(std::span<const dsp::CurvePoint> points, double a, double b) {
    if (a == b) {
        return direct(points, a);
    }
    std::vector<double> times{0, 1};
    for (const auto& p : points) {
        const double t = (p.input - a) / (b - a);
        if (t > 0 && t < 1) {
            times.push_back(t);
        }
    }
    std::sort(times.begin(), times.end());
    double result = 0;
    for (size_t i = 1; i < times.size(); ++i) {
        const double t = .5 * (times[i - 1] + times[i]);
        result += (times[i] - times[i - 1]) * direct(points, (1 - t) * a + t * b);
    }
    return result;
}

double quadrature(std::span<const dsp::CurvePoint> points, double a, double b) {
    double sum = 0;
    constexpr uint32_t steps = 65536;
    for (uint32_t i = 0; i < steps; ++i) {
        const double t = (i + .5) / steps;
        sum += direct(points, (1 - t) * a + t * b);
    }
    return sum / steps;
}

// Local trapezoid oracle for narrow intervals near large coordinates, where constructing
// a midpoint in the global coordinate system itself loses meaningful fractional bits.
double localReference(std::span<const dsp::CurvePoint> points, double a, double b) {
    if (a > b) {
        std::swap(a, b);
    }
    if (a == b) {
        return direct(points, a);
    }
    std::vector<double> cuts{a};
    for (const auto& p : points) {
        if (p.input > a && p.input < b) {
            cuts.push_back(p.input);
        }
    }
    cuts.push_back(b);
    double result = 0;
    for (size_t i = 1; i < cuts.size(); ++i) {
        result += (cuts[i] - cuts[i - 1]) / (b - a) *
                  (.5 * (direct(points, cuts[i - 1]) + direct(points, cuts[i])));
    }
    return result;
}

template <class Sample>
Sample checkedTick(dsp::AdaaWaveshaper<Sample>& unit, Sample input) noexcept KEEL_RT {
    return unit.tick(input);
}
} // namespace

KEEL_TEST(dsp_piecewise_curve_matches_independent_integrals) {
    base::NonRealtime nrt;
    std::array<dsp::CurvePoint, 64> dense{};
    for (uint32_t i = 0; i < dense.size(); ++i) {
        const double u = static_cast<double>(i) / 63;
        dense[i] = {-30 + 60 * u * u * u, 7 * std::sin(.7 * i)};
    }
    for (const auto points :
         {std::span<const dsp::CurvePoint>(hard), std::span<const dsp::CurvePoint>(folding),
          std::span<const dsp::CurvePoint>(asymmetric), std::span<const dsp::CurvePoint>(dense)}) {
        dsp::PiecewiseCurve curve;
        KEEL_REQUIRE(curve.prepare(nrt, points));
        KEEL_CHECK_EQ(curve.pointCount(), points.size());
        for (uint32_t i = 0; i < 2048; ++i) {
            const double a = -80 + 160 * static_cast<double>((i * 317u) % 2053) / 2052;
            const double b = -80 + 160 * static_cast<double>((i * 1031u + 113) % 2053) / 2052;
            KEEL_CHECK_NEAR(curve.value(a), direct(points, a), 3e-14);
            KEEL_CHECK_NEAR(curve.average(a, b), reference(points, a, b), 2e-13);
            KEEL_CHECK_EQ(curve.average(a, b), curve.average(b, a));
        }
    }
    for (const auto points :
         {std::span<const dsp::CurvePoint>(folding), std::span<const dsp::CurvePoint>(asymmetric)}) {
        dsp::PiecewiseCurve curve;
        KEEL_REQUIRE(curve.prepare(nrt, points));
        for (double a : {-4., -1.001, -.4, 0., .2, .999, 4.}) {
            for (double b : {-4., -.999, -.2, 0., .4, 1.001, 4.}) {
                KEEL_CHECK_NEAR(curve.average(a, b), quadrature(points, a, b), 1e-6);
            }
        }
    }
}

KEEL_TEST(dsp_piecewise_curve_local_precision_and_extremes) {
    base::NonRealtime nrt;
    // A small interval after a large accumulated area defeats naive global-prefix subtraction.
    const dsp::CurvePoint tiny[] = {{-64, 16},          {-1, 16},          {1, 16},
                                    {63.999999990, -2}, {63.999999994, 3}, {64, -4}};
    dsp::PiecewiseCurve curve;
    KEEL_REQUIRE(curve.prepare(nrt, tiny));
    for (double a : {63.999999990, 63.999999991, 63.999999993, 63.999999995}) {
        for (double b : {63.999999992, 63.999999994, 63.999999999, 64.}) {
            KEEL_CHECK_NEAR(curve.average(a, b), localReference(tiny, a, b), 2e-13);
        }
    }
    // Direct local trapezoids avoid midpoint coordinate rounding at this extreme domain/spacing ratio.
    const double expected =
        (.5 * (-2 + 3) * (tiny[4].input - tiny[3].input) + .5 * (3 - 4) * (tiny[5].input - tiny[4].input)) /
        (tiny[5].input - tiny[3].input);
    KEEL_CHECK_NEAR(curve.average(tiny[3].input, tiny[5].input), expected, 2e-13);
    const double huge = std::numeric_limits<double>::max();
    KEEL_CHECK_EQ(curve.average(-huge, huge), 6.);
    KEEL_CHECK_EQ(curve.average(huge, huge), -4.);
    KEEL_CHECK_EQ(curve.average(-huge, -huge), 16.);
    for (const auto& p : tiny) {
        const double low = std::nextafter(p.input, -huge), high = std::nextafter(p.input, huge);
        KEEL_CHECK(std::isfinite(curve.average(low, high)));
        KEEL_CHECK_NEAR(curve.average(low, high), localReference(tiny, low, high), 2e-13);
    }
    KEEL_REQUIRE(curve.prepare(nrt, folding));
    for (const auto& p : folding) {
        const double low = std::nextafter(p.input, -huge), high = std::nextafter(p.input, huge);
        KEEL_CHECK_NEAR(curve.average(low, high), p.output, 1e-12);
    }
    for (double invalid :
         {std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()}) {
        KEEL_CHECK_EQ(curve.value(invalid), 0);
        KEEL_CHECK_EQ(curve.average(0, invalid), 0);
    }
    KEEL_CHECK(sizeof(dsp::PiecewiseCurve) <= 3072);
    KEEL_CHECK(sizeof(dsp::AdaaWaveshaper<double>) <= 32);
}

namespace {
template <class Sample>
void hardReference(testing::Context& ctx) {
    base::NonRealtime nrt;
    dsp::PiecewiseCurve curve;
    KEEL_REQUIRE(curve.prepare(nrt, hard));
    dsp::AdaaWaveshaper<Sample> generic;
    KEEL_REQUIRE(generic.prepare(nrt, curve));
    dsp::AdaaClipper<Sample> analytic;
    constexpr Sample huge = std::numeric_limits<Sample>::max();
    const std::array levels{-huge,     -huge / 2,   Sample{-64}, Sample{-2}, Sample{-1}, static_cast<Sample>(-.3),
                            Sample{0}, Sample{.75}, Sample{1},   Sample{4},  huge};
    for (Sample a : levels) {
        for (Sample b : levels) {
            analytic.reset(a);
            generic.reset(a);
            KEEL_CHECK_NEAR(generic.tick(b), analytic.tick(b), (std::same_as<Sample, float> ? 2e-6 : 2e-13));
        }
    }
    for (Sample invalid :
         {std::numeric_limits<Sample>::infinity(), std::numeric_limits<Sample>::quiet_NaN()}) {
        generic.reset(Sample{4});
        KEEL_CHECK_EQ(generic.tick(invalid), Sample{0});
        KEEL_CHECK_EQ(generic.tick(Sample{1}), Sample{.5});
        generic.reset(invalid);
        KEEL_CHECK_EQ(generic.tick(Sample{1}), Sample{.5});
    }
    Sample result{};
    KEEL_CHECK_REALTIME_SAFE("prepared curve tick",
                             [&]() noexcept { result = checkedTick(generic, Sample{2}); });
    KEEL_CHECK_EQ(result, Sample{1});
}
} // namespace

KEEL_TEST(dsp_piecewise_waveshaper_matches_analytic_hard_clipper) {
    hardReference<float>(ctx);
    hardReference<double>(ctx);
}

KEEL_TEST(dsp_piecewise_curve_preparation_is_transactional) {
    base::NonRealtime nrt;
    dsp::PiecewiseCurve curve, empty;
    KEEL_CHECK_EQ(empty.average(-1, 1), 0);
    KEEL_CHECK_EQ(empty.value(0), 0);
    KEEL_REQUIRE(curve.prepare(nrt, folding));
    dsp::AdaaWaveshaper<double> unit;
    KEEL_CHECK_EQ(unit.tick(1), 0);
    KEEL_REQUIRE(unit.prepare(nrt, curve));
    unit.reset(.5);
    KEEL_CHECK(!unit.restart(empty));
    KEEL_CHECK_NEAR(unit.tick(1), -.75, 1e-14);
    std::array<dsp::CurvePoint, 65> tooMany{};
    KEEL_CHECK(!curve.prepare(nrt, {}));
    KEEL_CHECK(!curve.prepare(nrt, {hard, 1}));
    KEEL_CHECK(!curve.prepare(nrt, tooMany));
    for (const auto bad :
         {dsp::CurvePoint{-1, -1}, dsp::CurvePoint{-1 + 1e-10, 1}, dsp::CurvePoint{65, 1},
          dsp::CurvePoint{1, 17}, dsp::CurvePoint{1, std::numeric_limits<double>::quiet_NaN()},
          dsp::CurvePoint{std::numeric_limits<double>::infinity(), 1}}) {
        const dsp::CurvePoint points[] = {{-1, -1}, bad};
        KEEL_CHECK(!curve.prepare(nrt, points));
        KEEL_CHECK_EQ(curve.pointCount(), 5u);
        KEEL_CHECK_EQ(curve.value(1), -1);
    }
    KEEL_REQUIRE(empty.prepare(nrt, hard));
    bool restarted = false;
    KEEL_CHECK_REALTIME_SAFE("prepared curve restart",
                             [&]() noexcept { restarted = unit.restart(empty).ok(); });
    KEEL_CHECK(restarted);
    KEEL_CHECK_EQ(unit.tick(1), .5);
}

KEEL_TEST(dsp_piecewise_waveshaper_block_replay_sharing_and_linear_response) {
    base::NonRealtime nrt;
    dsp::PiecewiseCurve curve;
    KEEL_REQUIRE(curve.prepare(nrt, asymmetric));
    std::array<double, 2051> input{}, expected{}, actual{};
    for (uint32_t i = 0; i < input.size(); ++i) {
        input[i] = 4 * std::sin(.213 * i) + .7 * std::cos(.131 * i);
    }
    dsp::AdaaWaveshaper<double> one, other;
    KEEL_REQUIRE(one.prepare(nrt, curve));
    KEEL_REQUIRE(other.prepare(nrt, curve));
    one.process(input.data(), expected.data(), static_cast<uint32_t>(input.size()));
    for (uint32_t block : {1u, 7u, 31u, 512u}) {
        other.reset();
        actual = input;
        for (uint32_t at = 0; at < actual.size();) {
            const auto count = std::min<uint32_t>(block, static_cast<uint32_t>(actual.size()) - at);
            other.process(nullptr, nullptr, 0);
            other.process(actual.data() + at, actual.data() + at, count);
            at += count;
        }
        KEEL_CHECK(actual == expected);
    }
    KEEL_REQUIRE(curve.prepare(nrt, hard)); // both borrowers stopped; reset before resuming
    other.reset();
    KEEL_CHECK_EQ(other.tick(.25), .125);
    KEEL_CHECK_EQ(other.tick(0), .125);
    KEEL_CHECK_EQ(other.tick(0), 0);
    for (double frequency : {100., 4000., 8000., 20000.}) {
        const double omega = 2 * 3.14159265358979323846 * frequency / 48000;
        other.reset(.25 * std::cos(-omega));
        for (uint32_t i = 0; i < 1024; ++i) {
            const double expectedTone = .25 * std::cos(omega * .5) * std::cos(omega * (i - .5));
            KEEL_CHECK_NEAR(other.tick(.25 * std::cos(omega * i)), expectedTone, 1e-13);
        }
    }
}
