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
constexpr dsp::CurvePoint soft[] = {{-1, -1}, {1, 1}};
constexpr dsp::CurvePoint folding[] = {{-3, -1}, {-1, 1}, {0, 0}, {1, -1}, {3, 1}};
constexpr dsp::CurvePoint asymmetric[] = {{-2, -.7}, {-.4, -.3}, {0, 0}, {.2, .6}, {1, .9}};

// Independent Hermite basis, direct unscaled harmonic slopes and sequential Simpson
// integration. No Bezier controls, Gauss nodes, area tree or stored reciprocals.
struct Reference {
    std::span<const dsp::CurvePoint> points;
    std::vector<double> slopes;
    explicit Reference(std::span<const dsp::CurvePoint> p) : points(p), slopes(p.size()) {
        for (size_t i = 1; i + 1 < p.size(); ++i) {
            const double a = p[i].input - p[i - 1].input, b = p[i + 1].input - p[i].input;
            const double left = (p[i].output - p[i - 1].output) / a;
            const double right = (p[i + 1].output - p[i].output) / b;
            if ((left > 0 && right > 0) || (left < 0 && right < 0)) {
                slopes[i] = 3 * (a + b) / ((2 * b + a) / left + (b + 2 * a) / right);
            }
        }
    }
    double local(size_t i, double t) const {
        const double h = points[i + 1].input - points[i].input;
        const double t2 = t * t, t3 = t2 * t;
        return (2 * t3 - 3 * t2 + 1) * points[i].output + (t3 - 2 * t2 + t) * h * slopes[i] +
               (-2 * t3 + 3 * t2) * points[i + 1].output + (t3 - t2) * h * slopes[i + 1];
    }
    double value(double x) const {
        if (x <= points.front().input) {
            return points.front().output;
        }
        for (size_t i = 0; i + 1 < points.size(); ++i) {
            if (x <= points[i + 1].input) {
                return local(i, (x - points[i].input) / (points[i + 1].input - points[i].input));
            }
        }
        return points.back().output;
    }
    double average(double a, double b) const {
        if (a > b) {
            std::swap(a, b);
        }
        if (a == b) {
            return value(a);
        }
        double sum = 0;
        if (a < points.front().input) {
            sum += (std::min(b, points.front().input) - a) / (b - a) * points.front().output;
        }
        for (size_t i = 0; i + 1 < points.size(); ++i) {
            const double low = std::max(a, points[i].input), high = std::min(b, points[i + 1].input);
            if (low < high) {
                const double h = points[i + 1].input - points[i].input;
                const double u = (low - points[i].input) / h, v = (high - points[i].input) / h;
                sum += (high - low) / (b - a) * (local(i, u) + 4 * local(i, (u + v) / 2) + local(i, v)) / 6;
            }
        }
        if (b > points.back().input) {
            sum += (b - std::max(a, points.back().input)) / (b - a) * points.back().output;
        }
        return sum;
    }
};

template <class Sample>
Sample checkedTick(dsp::AdaaWaveshaper<Sample, dsp::CubicCurve>& unit, Sample x) noexcept KEEL_RT {
    return unit.tick(x);
}

template <class Sample>
void analytic(testing::Context& ctx) {
    base::NonRealtime nrt;
    dsp::CubicCurve curve;
    KEEL_REQUIRE(curve.prepare(nrt, soft));
    dsp::AdaaWaveshaper<Sample, dsp::CubicCurve> unit;
    KEEL_REQUIRE(unit.prepare(nrt, curve));
    dsp::AdaaClipper<Sample> oracle(dsp::ClipCurve::SoftCubic);
    const auto huge = std::numeric_limits<Sample>::max();
    for (Sample a :
         {-huge, -huge / 2, Sample{-3}, Sample{-1}, static_cast<Sample>(-.3), Sample{0}, Sample{.5}, Sample{1}, huge}) {
        for (Sample b : {-huge, -huge / 2, Sample{-3}, Sample{-1}, static_cast<Sample>(-.3), Sample{0}, Sample{.5},
                         Sample{1}, huge}) {
            unit.reset(a);
            oracle.reset(a);
            KEEL_CHECK_NEAR(unit.tick(b), oracle.tick(b), (std::same_as<Sample, float> ? 2e-6 : 2e-13));
        }
    }
    for (Sample invalid :
         {std::numeric_limits<Sample>::infinity(), std::numeric_limits<Sample>::quiet_NaN()}) {
        KEEL_CHECK_EQ(unit.tick(invalid), Sample{0});
        KEEL_CHECK_NEAR(unit.tick(Sample{1}), Sample{.625}, 2e-13);
        unit.reset(invalid);
        KEEL_CHECK_NEAR(unit.tick(Sample{1}), Sample{.625}, 2e-13);
    }
    Sample result{};
    KEEL_CHECK_REALTIME_SAFE("cubic curve tick", [&]() noexcept { result = checkedTick(unit, Sample{2}); });
    KEEL_CHECK_EQ(result, Sample{1});
}
} // namespace

KEEL_TEST(dsp_cubic_curve_independent_integrals_and_shape) {
    base::NonRealtime nrt;
    std::array<dsp::CurvePoint, 64> dense{};
    for (uint32_t i = 0; i < dense.size(); ++i) {
        const double u = static_cast<double>(i) / 63;
        dense[i] = {-30 + 60 * u * u * u, 7 * std::sin(.7 * i)};
    }
    const dsp::CurvePoint uneven[] = {{-64, -16}, {-1, -1},     {-.999999998, 0},
                                      {0, .001},  {1e-9, .001}, {64, 16}};
    for (const auto points :
         {std::span<const dsp::CurvePoint>(soft), std::span<const dsp::CurvePoint>(folding),
          std::span<const dsp::CurvePoint>(asymmetric), std::span<const dsp::CurvePoint>(dense),
          std::span<const dsp::CurvePoint>(uneven)}) {
        dsp::CubicCurve curve;
        KEEL_REQUIRE(curve.prepare(nrt, points));
        Reference ref(points);
        for (uint32_t i = 0; i < 2048; ++i) {
            const double a = -80 + 160 * static_cast<double>((i * 317u) % 2053) / 2052;
            const double b = -80 + 160 * static_cast<double>((i * 1031u + 113) % 2053) / 2052;
            KEEL_CHECK_NEAR(curve.value(a), ref.value(a), 2e-13);
            KEEL_CHECK_NEAR(curve.average(a, b), ref.average(a, b), 2e-13);
            KEEL_CHECK_EQ(curve.average(a, b), curve.average(b, a));
        }
        for (size_t i = 0; i < points.size(); ++i) {
            KEEL_CHECK_NEAR(curve.value(points[i].input), points[i].output, 2e-13);
            // Compare analytic derivative to independently computed tangent. The relative
            // tolerance allows control-ordinate subtraction at extremely narrow intervals.
            KEEL_CHECK_NEAR(curve.derivative(points[i].input), ref.slopes[i],
                            2e-5 * (1 + std::abs(ref.slopes[i])));
            if (i + 1 == points.size()) {
                continue;
            }
            const double low = std::min(points[i].output, points[i + 1].output);
            const double high = std::max(points[i].output, points[i + 1].output);
            double previous = curve.value(points[i].input);
            for (uint32_t j = 1; j <= 128; ++j) {
                const double x = points[i].input + (points[i + 1].input - points[i].input) * j / 128;
                const double y = curve.value(x);
                KEEL_CHECK(y >= low - 2e-13 && y <= high + 2e-13);
                KEEL_CHECK(points[i + 1].output >= points[i].output ? y >= previous - 2e-13
                                                                    : y <= previous + 2e-13);
                previous = y;
            }
        }
    }
    // C1 continuity checked from both sides of ordinary knots (not a finite-difference estimate).
    dsp::CubicCurve curve;
    KEEL_REQUIRE(curve.prepare(nrt, asymmetric));
    for (const auto& p : asymmetric) {
        KEEL_CHECK_NEAR(curve.derivative(std::nextafter(p.input, -64.)),
                        curve.derivative(std::nextafter(p.input, 64.)), 2e-13);
    }
    KEEL_CHECK_EQ(curve.derivative(-64), 0);
    KEEL_CHECK_EQ(curve.derivative(64), 0);
}

KEEL_TEST(dsp_cubic_curve_local_precision_and_extremes) {
    base::NonRealtime nrt;
    const dsp::CurvePoint tiny[] = {{-64, 16},          {-1, 16},          {1, 16},
                                    {63.999999990, -2}, {63.999999994, 3}, {64, -4}};
    dsp::CubicCurve curve;
    KEEL_REQUIRE(curve.prepare(nrt, tiny));
    Reference ref(tiny);
    for (double a : {63.999999990, 63.999999991, 63.999999993, 63.999999995}) {
        for (double b : {63.999999992, 63.999999994, 63.999999999, 64.}) {
            KEEL_CHECK_NEAR(curve.average(a, b), ref.average(a, b), 2e-13);
        }
    }
    constexpr double huge = std::numeric_limits<double>::max();
    for (const auto& p : tiny) {
        const double a = std::nextafter(p.input, -huge), b = std::nextafter(p.input, huge);
        KEEL_CHECK_NEAR(curve.average(a, b), ref.average(a, b), 2e-13);
        KEEL_CHECK_NEAR(curve.average(a, a), ref.value(a), 2e-13);
    }
    KEEL_CHECK_EQ(curve.average(-huge, huge), 6.);
    KEEL_CHECK_EQ(curve.average(huge, huge), -4.);
    KEEL_CHECK_EQ(curve.average(-huge, -huge), 16.);
    for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
        KEEL_CHECK_EQ(curve.value(bad), 0);
        KEEL_CHECK_EQ(curve.derivative(bad), 0);
        KEEL_CHECK_EQ(curve.average(bad, 1), 0);
        KEEL_CHECK_EQ(curve.average(1, bad), 0);
    }
    // Tiny slopes exercise preparation without reciprocal overflow or NaN.
    const dsp::CurvePoint small[] = {{-1, -1e-310}, {0, 0}, {1, 1e-310}};
    KEEL_REQUIRE(curve.prepare(nrt, small));
    KEEL_CHECK(std::isfinite(curve.average(-.1, .8)));
    KEEL_CHECK(sizeof(curve) <= 4096);
    KEEL_CHECK((sizeof(dsp::AdaaWaveshaper<double, dsp::CubicCurve>) <= 32));
}

KEEL_TEST(dsp_cubic_waveshaper_matches_analytic_soft_clipper) {
    analytic<float>(ctx);
    analytic<double>(ctx);
}

KEEL_TEST(dsp_cubic_curve_transactional_preparation_and_replay) {
    base::NonRealtime nrt;
    dsp::CubicCurve curve, empty;
    KEEL_CHECK_EQ(empty.value(0), 0);
    KEEL_CHECK_EQ(empty.derivative(0), 0);
    KEEL_CHECK_EQ(empty.average(0, 1), 0);
    dsp::AdaaWaveshaper<double, dsp::CubicCurve> one, other;
    KEEL_CHECK_EQ(one.tick(1), 0);
    KEEL_REQUIRE(curve.prepare(nrt, asymmetric));
    KEEL_REQUIRE(one.prepare(nrt, curve));
    KEEL_REQUIRE(other.prepare(nrt, curve));
    one.reset(.5);
    KEEL_CHECK(!one.restart(empty));
    KEEL_CHECK_NEAR(one.tick(1), curve.average(.5, 1), 2e-13);
    std::array<dsp::CurvePoint, 65> tooMany{};
    KEEL_CHECK(!curve.prepare(nrt, {}));
    KEEL_CHECK(!curve.prepare(nrt, {soft, 1}));
    KEEL_CHECK(!curve.prepare(nrt, tooMany));
    const double before = curve.average(-1, .3);
    for (const auto bad :
         {dsp::CurvePoint{-1, -1}, dsp::CurvePoint{-1 + 1e-10, 1}, dsp::CurvePoint{65, 1},
          dsp::CurvePoint{1, 17}, dsp::CurvePoint{1, std::numeric_limits<double>::quiet_NaN()},
          dsp::CurvePoint{std::numeric_limits<double>::infinity(), 1}}) {
        const dsp::CurvePoint points[] = {{-1, -1}, bad};
        KEEL_CHECK(!curve.prepare(nrt, points));
        KEEL_CHECK_EQ(curve.pointCount(), 5u);
        KEEL_CHECK_EQ(curve.average(-1, .3), before);
    }
    std::array<double, 2051> input{}, expected{}, actual{};
    for (uint32_t i = 0; i < input.size(); ++i) {
        input[i] = 4 * std::sin(.213 * i) + .7 * std::cos(.131 * i);
    }
    one.reset();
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
    KEEL_REQUIRE(empty.prepare(nrt, soft));
    bool restarted = false;
    KEEL_CHECK_REALTIME_SAFE("cubic curve restart",
                             [&]() noexcept { restarted = other.restart(empty).ok(); });
    KEEL_CHECK(restarted);
    KEEL_CHECK_NEAR(other.tick(1), .625, 2e-13);
    // Affine interior is preserved when three consecutive secants agree; ADAA still filters it.
    const dsp::CurvePoint affine[] = {{-3, -3}, {-1, -1}, {1, 1}, {3, 3}};
    KEEL_REQUIRE(curve.prepare(nrt, affine)); // borrowers quiescent; reset before reuse
    one.reset();
    for (uint32_t i = 0; i < 1024; ++i) {
        const double x = .25 * std::sin(.3 * i), last = i == 0 ? 0 : .25 * std::sin(.3 * (i - 1));
        KEEL_CHECK_NEAR(one.tick(x), .5 * (x + last), 2e-13);
    }
}
