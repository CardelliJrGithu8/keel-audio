#include <keel/dsp/gain_reduction_curve.hpp>
#include <keel/testing/test.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

using namespace keel;

namespace {

using Curve = dsp::GainReductionCurve;

constexpr double kInfinity = std::numeric_limits<double>::infinity();

// Giannoulis, Massberg and Reiss (JAES 2012), equation (4), transcribed in double with the paper's
// own conditions: the output level for input level x.
double publishedOutput(double x, double threshold, double ratio, double knee) {
    const double inverseRatio = 1.0 / ratio;
    if (2.0 * (x - threshold) < -knee) {
        return x;
    }
    if (knee > 0.0 && 2.0 * std::fabs(x - threshold) <= knee) { // a hard knee's middle piece is 0/0 at T
        const double rise = x - threshold + knee / 2.0;
        return x + (inverseRatio - 1.0) * rise * rise / (2.0 * knee);
    }
    return threshold + (x - threshold) * inverseRatio;
}

// The implementation's own function in double, for slopes free of float rounding.
double exactReduction(double level, double threshold, double ratio, double knee) {
    return Curve::reduction(level - threshold, knee / 2.0, 1.0 - 1.0 / ratio);
}

} // namespace

KEEL_TEST(dsp_gain_reduction_curve_matches_the_published_piecewise_equations) {
    double worst = 0.0;
    std::size_t points = 0;
    for (const double threshold : {-60.0, -24.0, -6.0, 0.0, 12.0}) {
        for (const double ratio : {1.0, 1.5, 2.0, 4.0, 10.0, 100.0, kInfinity}) {
            for (const double knee : {0.0, 0.5, 6.0, 12.0, 48.0}) {
                const Curve curve(static_cast<float>(threshold), static_cast<float>(ratio),
                                  static_cast<float>(knee));
                for (int step = -10000; step <= 3000; ++step) {
                    const double level = 0.01 * static_cast<double>(step);
                    const auto x = static_cast<float>(level);
                    const double expected = publishedOutput(static_cast<double>(x), threshold, ratio, knee);
                    const double error = std::fabs(static_cast<double>(curve.outputDb(x)) - expected);
                    const double reductionError = std::fabs(static_cast<double>(curve.reductionDb(x)) -
                                                            (static_cast<double>(x) - expected));
                    worst = std::max({worst, error, reductionError});
                    ++points;
                }
            }
        }
    }
    std::printf("gain reduction curve: %zu points, worst |float curve - published equation| %.3e dB\n",
                points, worst);
    // Float rounding of a handful of operations on values up to 100 dB (one ulp there is 7.6e-6).
    KEEL_CHECK(worst <= 5.0e-5);
}

KEEL_TEST(dsp_gain_reduction_curve_is_continuous_in_value_and_slope_at_the_knee_edges) {
    double worstValueJump = 0.0;
    double worstSlopeJump = 0.0;
    double worstFloatJump = 0.0;
    constexpr double kGap = 1.0e-9;  // either side of an edge
    constexpr double kStep = 1.0e-5; // one-sided difference step
    for (const double threshold : {-40.0, -10.0, 0.0}) {
        for (const double ratio : {1.25, 2.0, 4.0, 20.0, kInfinity}) {
            for (const double knee : {0.1, 3.0, 10.0, 40.0}) {
                const double slope = 1.0 - 1.0 / ratio;
                const Curve curve(static_cast<float>(threshold), static_cast<float>(ratio),
                                  static_cast<float>(knee));
                for (const double edge : {threshold - knee / 2.0, threshold + knee / 2.0}) {
                    const auto at = [&](double level) {
                        return exactReduction(level, threshold, ratio, knee);
                    };
                    worstValueJump = std::max(worstValueJump, std::fabs(at(edge + kGap) - at(edge - kGap)));
                    const double below = (at(edge - kGap) - at(edge - kGap - kStep)) / kStep;
                    const double above = (at(edge + kGap + kStep) - at(edge + kGap)) / kStep;
                    worstSlopeJump = std::max(worstSlopeJump, std::fabs(above - below));
                    // Output slopes: 1 below the knee, 1/R above it (the reduction's slopes 0 and s).
                    const bool lower = edge < threshold;
                    KEEL_CHECK(std::fabs((lower ? below : above) - (lower ? 0.0 : slope)) <= 1.0e-4);
                    const auto edgeFloat = static_cast<float>(edge);
                    const float before = std::nextafter(edgeFloat, -std::numeric_limits<float>::infinity());
                    const float after = std::nextafter(edgeFloat, std::numeric_limits<float>::infinity());
                    worstFloatJump = std::max(
                        worstFloatJump,
                        static_cast<double>(std::fabs(curve.reductionDb(after) - curve.reductionDb(before))));
                }
            }
        }
    }
    std::printf(
        "knee edges: worst value jump %.3e dB, worst slope jump %.3e (double); worst float jump across "
        "one ulp %.3e dB\n",
        worstValueJump, worstSlopeJump, worstFloatJump);
    KEEL_CHECK(worstValueJump <= 1.0e-8);
    KEEL_CHECK(worstSlopeJump <= 1.0e-4);
    KEEL_CHECK(worstFloatJump <= 2.0e-5);

    // A hard knee joins in value with the slope stepping from 0 to s.
    const Curve hard(-20.0f, 4.0f, 0.0f);
    KEEL_CHECK_EQ(hard.reductionDb(-20.0f), 0.0f);
    KEEL_CHECK_NEAR(hard.reductionDb(-19.0f), 0.75f, 1.0e-6f);
    KEEL_CHECK_EQ(hard.reductionDb(-21.0f), 0.0f);
}

KEEL_TEST(dsp_gain_reduction_curve_clamps_its_parameters_and_never_expands) {
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const Curve unity;
    KEEL_CHECK_EQ(unity.reductionDb(30.0f), 0.0f);
    const Curve clamped(nan, nan, nan);
    KEEL_CHECK_EQ(clamped.thresholdDb(), Curve::kMinThresholdDb);
    KEEL_CHECK_EQ(clamped.ratio(), 1.0f);
    KEEL_CHECK_EQ(clamped.kneeDb(), 0.0f);
    KEEL_CHECK_EQ(clamped.slope(), 0.0f);
    const Curve high(100.0f, 0.5f, 100.0f);
    KEEL_CHECK_EQ(high.thresholdDb(), Curve::kMaxThresholdDb);
    KEEL_CHECK_EQ(high.ratio(), 1.0f);
    KEEL_CHECK_EQ(high.kneeDb(), Curve::kMaxKneeDb);
    const Curve limiting(-10.0f, std::numeric_limits<float>::infinity(), 0.0f);
    KEEL_CHECK_EQ(limiting.slope(), 1.0f);
    KEEL_CHECK_EQ(limiting.outputDb(5.0f), -10.0f);

    std::size_t violations = 0;
    for (const float ratio : {1.0f, 1.01f, 3.0f, 1000.0f, std::numeric_limits<float>::infinity()}) {
        for (const float knee : {0.0f, 1.0f, 24.0f}) {
            const Curve curve(-30.0f, ratio, knee);
            float previous = curve.outputDb(-200.0f);
            for (int step = -20000; step <= 5000; ++step) {
                const float level = 0.01f * static_cast<float>(step);
                const float reduction = curve.reductionDb(level);
                const float output = curve.outputDb(level);
                violations += (reduction >= 0.0f && output >= previous - 1.0e-5f) ? 0 : 1;
                previous = output;
            }
        }
    }
    KEEL_CHECK_EQ(violations, std::size_t{0});
}
