#include <keel/dsp/window.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/result.hpp>
#include <keel/base/rt_guard.hpp>

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

using keel::base::BaseError;
using keel::testing::RealtimeProbe;
using keel::base::Status;
using keel::dsp::BreakPoint;
using keel::dsp::breakpointValue;
using keel::dsp::isShapedWindow;
using keel::dsp::isSymmetricWindow;
using keel::dsp::kWindowTypeCount;
using keel::dsp::overlapAddDeviation;
using keel::dsp::overlapAddGain;
using keel::dsp::validateBreakPoints;
using keel::dsp::WindowBank;
using keel::dsp::WindowTable;
using keel::dsp::WindowType;
using keel::dsp::windowValue;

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
    SilentViolations(const SilentViolations&) = delete;
    SilentViolations& operator=(const SilentViolations&) = delete;
};

constexpr int kGrid = WindowTable::GridPoints;               // 1024
constexpr int kStored = WindowTable::GridPoints + 2;         // 1026 (two guard entries)
constexpr double kGridD = static_cast<double>(kGrid);

/// One bank for the whole file: the constructor runs ~52k transcendental evaluations and
/// allocates ~420 KB, so building one per test case would dominate the run time.
[[nodiscard]] WindowBank& mutableBank()
{
    static WindowBank instance;
    return instance;
}

[[nodiscard]] const WindowBank& bank()
{
    return mutableBank();
}

[[nodiscard]] const char* windowTypeName(WindowType type) noexcept
{
    switch (type) {
    case WindowType::Hann:
        return "Hann";
    case WindowType::Hamming:
        return "Hamming";
    case WindowType::Blackman:
        return "Blackman";
    case WindowType::BlackmanHarris:
        return "BlackmanHarris";
    case WindowType::Gaussian:
        return "Gaussian";
    case WindowType::Tukey:
        return "Tukey";
    case WindowType::Trapezoid:
        return "Trapezoid";
    case WindowType::Triangle:
        return "Triangle";
    case WindowType::Lanczos:
        return "Lanczos";
    case WindowType::Exponential:
        return "Exponential";
    case WindowType::ReverseExponential:
        return "ReverseExponential";
    case WindowType::Breakpoint:
        return "Breakpoint";
    }
    return "unknown";
}

/// Ceiling for |at((k + 0.5) / N) - w((k + 0.5) / N)|, i.e. the error of the linear
/// interpolation between two grid points. For a smooth window the bound is |w''| h^2 / 8 with
/// h = 1/1024, so it is a property of the window's curvature, not of the implementation.
[[nodiscard]] double midpointCeiling(WindowType type) noexcept
{
    switch (type) {
    case WindowType::Hann:      // measured 2.4e-6
    case WindowType::Hamming:   // measured 2.2e-6
    case WindowType::Blackman:  // measured 3.9e-6
    case WindowType::Lanczos:   // measured 1.6e-6
        return 5.0e-6;
    case WindowType::BlackmanHarris:
        // |w''| = 45.7 at p = 0.5 gives 5.45e-6 (measured), just above the 5e-6 of the other
        // cosine windows.
        return 7.0e-6;
    case WindowType::Gaussian:
        return 6.0e-5;  // measured 4.8e-5 at sigma = 0.05 (step 0)
    case WindowType::Tukey:
        // The taper is a half cosine over h = round(alpha/2 * N)/N; at step 1 h is 34/1024 and
        // the curvature 0.5 (pi/h)^2 = 4.5e3 gives 5.33e-4 (measured). Step 15 (alpha = 1, i.e.
        // Hann) is checked separately against 5e-6.
        return 6.5e-4;
    case WindowType::Exponential:
    case WindowType::ReverseExponential:
        return 2.0e-5;  // measured 1.19e-5 at k = 10 (step 15)
    case WindowType::Trapezoid:
    case WindowType::Triangle:
    case WindowType::Breakpoint:
        // Piecewise linear with every kink quantised onto the grid, so only the float rounding
        // of the two table entries and of the interpolation itself remains (measured 5.9e-8).
        return 1.5e-7;
    }
    return 5.0e-6;
}

/// The double value the constructor tabulates at grid point k, including the mirroring used for
/// the symmetric types.
[[nodiscard]] double gridValue(WindowType type, float shape01, int k)
{
    const int source = (isSymmetricWindow(type) && k > kGrid / 2) ? (kGrid - k) : k;
    return windowValue(type, shape01, static_cast<double>(source) / kGridD);
}

[[nodiscard]] float gridPhase(int k) noexcept
{
    return static_cast<float>(k) / static_cast<float>(kGrid);
}

[[nodiscard]] float midpointPhase(int k) noexcept
{
    return (static_cast<float>(k) + 0.5f) / static_cast<float>(kGrid);
}

[[nodiscard]] double relativeError(double got, double expected) noexcept
{
    const double scale = std::fmax(1.0, std::fabs(expected));
    return std::fabs(got - expected) / scale;
}

}  // namespace

TEST_CASE("WindowTable matches the closed form at every grid point for every type and shape step")
{
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
            const float shape = WindowBank::shapeValue(step);
            const WindowTable& table = bank().get(type, shape);
            double worst = 0.0;
            for (int k = 0; k <= kGrid; ++k) {
                const double reference = windowValue(type, shape, static_cast<double>(k) / kGridD);
                const double got = static_cast<double>(table.at(gridPhase(k)));
                worst = std::fmax(worst, std::fabs(got - reference));
            }
            INFO(windowTypeName(type) << " step " << step << " worst " << worst);
            REQUIRE(worst <= 1.0e-6);
        }
    }
}

TEST_CASE("WindowTable midpoint interpolation stays within the per-type ceiling")
{
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        const double ceiling = midpointCeiling(type);
        for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
            const float shape = WindowBank::shapeValue(step);
            const WindowTable& table = bank().get(type, shape);
            double worst = 0.0;
            for (int k = 0; k < kGrid; ++k) {
                const double p = (static_cast<double>(k) + 0.5) / kGridD;
                const double reference = windowValue(type, shape, p);
                const double got = static_cast<double>(table.at(midpointPhase(k)));
                worst = std::fmax(worst, std::fabs(got - reference));
            }
            INFO(windowTypeName(type) << " step " << step << " worst " << worst);
            REQUIRE(worst <= ceiling);
        }
    }

    // Tukey at maximum shape is Hann, so it must meet the cosine-window ceiling as well.
    {
        const WindowTable& tukey = bank().get(WindowType::Tukey, 1.0f);
        double worst = 0.0;
        for (int k = 0; k < kGrid; ++k) {
            const double p = (static_cast<double>(k) + 0.5) / kGridD;
            worst = std::fmax(worst, std::fabs(static_cast<double>(tukey.at(midpointPhase(k))) -
                                               windowValue(WindowType::Tukey, 1.0f, p)));
        }
        INFO("Tukey step 15 worst " << worst);
        REQUIRE(worst <= 5.0e-6);
    }
}

TEST_CASE("WindowTable is bit-exactly symmetric for the symmetric window types")
{
    int symmetricTypes = 0;
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        if (!isSymmetricWindow(type)) {
            continue;
        }
        ++symmetricTypes;
        for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
            const WindowTable& table = bank().get(type, WindowBank::shapeValue(step));
            int mismatches = 0;
            for (int k = 0; k <= kGrid; ++k) {
                const float p = gridPhase(k);
                if (table.at(p) != table.at(1.0f - p)) {
                    ++mismatches;
                }
            }
            INFO(windowTypeName(type) << " step " << step);
            REQUIRE(mismatches == 0);
        }
    }
    // Everything except Exponential, ReverseExponential and Breakpoint.
    REQUIRE(symmetricTypes == kWindowTypeCount - 3);
    REQUIRE_FALSE(isSymmetricWindow(WindowType::Exponential));
    REQUIRE_FALSE(isSymmetricWindow(WindowType::ReverseExponential));
    REQUIRE_FALSE(isSymmetricWindow(WindowType::Breakpoint));
}

TEST_CASE("WindowTable endpoints are exactly zero for the zero-endpoint types")
{
    for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
        const float shape = WindowBank::shapeValue(step);
        for (const WindowType type :
             {WindowType::Hann, WindowType::Blackman, WindowType::Gaussian, WindowType::Triangle,
              WindowType::Lanczos, WindowType::Breakpoint}) {
            const WindowTable& table = bank().get(type, shape);
            INFO(windowTypeName(type) << " step " << step);
            REQUIRE(table.at(0.0f) == 0.0f);
            REQUIRE(table.at(1.0f) == 0.0f);
        }
        // Tukey and Trapezoid are rectangular at shape 0 and tapered from step 1 upwards.
        for (const WindowType type : {WindowType::Tukey, WindowType::Trapezoid}) {
            const WindowTable& table = bank().get(type, shape);
            INFO(windowTypeName(type) << " step " << step);
            if (step == 0) {
                REQUIRE(table.at(0.0f) == 1.0f);
                REQUIRE(table.at(1.0f) == 1.0f);
            } else {
                REQUIRE(table.at(0.0f) == 0.0f);
                REQUIRE(table.at(1.0f) == 0.0f);
            }
        }
        // The normalised exponentials reach exactly zero at their far end and 1 at the near one.
        const WindowTable& exponential = bank().get(WindowType::Exponential, shape);
        REQUIRE(exponential.at(0.0f) == 1.0f);
        REQUIRE(exponential.at(1.0f) == 0.0f);
        const WindowTable& reverse = bank().get(WindowType::ReverseExponential, shape);
        REQUIRE(reverse.at(0.0f) == 0.0f);
        REQUIRE(reverse.at(1.0f) == 1.0f);
    }
}

TEST_CASE("Hamming and BlackmanHarris keep their documented non-zero endpoints")
{
    const WindowTable& hamming = bank().get(WindowType::Hamming, 0.0f);
    REQUIRE(hamming.at(0.0f) == 0.08f);  // 0.54 - 0.46, the classic coefficients
    REQUIRE(hamming.at(1.0f) == hamming.at(0.0f));

    const WindowTable& blackmanHarris = bank().get(WindowType::BlackmanHarris, 0.0f);
    REQUIRE(std::fabs(blackmanHarris.at(0.0f) - 6.0e-5f) <= 1.0e-7f);
    REQUIRE(blackmanHarris.at(1.0f) == blackmanHarris.at(0.0f));

    // Both peak at 1 in the middle.
    REQUIRE(std::fabs(hamming.at(0.5f) - 1.0f) <= 1.0e-6f);
    REQUIRE(std::fabs(blackmanHarris.at(0.5f) - 1.0f) <= 1.0e-6f);
}

TEST_CASE("Trapezoid at maximum shape equals the Triangle table bit for bit")
{
    const WindowTable& triangle = bank().get(WindowType::Triangle, 0.0f);
    const WindowTable& trapezoid = bank().get(WindowType::Trapezoid, 1.0f);
    REQUIRE(&triangle != &trapezoid);

    int mismatches = 0;
    for (int k = 0; k < kStored; ++k) {
        if (triangle.data()[k] != trapezoid.data()[k]) {
            ++mismatches;
        }
    }
    REQUIRE(mismatches == 0);
    REQUIRE(triangle.sum() == trapezoid.sum());
    REQUIRE(triangle.sumSquared() == trapezoid.sumSquared());

    // A trapezoid with ramps of a = 0.5 is 2p on the way up.
    REQUIRE(trapezoid.at(0.25f) == 0.5f);
    REQUIRE(trapezoid.at(0.5f) == 1.0f);
}

TEST_CASE("Tukey at maximum shape matches Hann and at zero shape is all ones")
{
    const WindowTable& hann = bank().get(WindowType::Hann, 0.0f);
    const WindowTable& tukeyFull = bank().get(WindowType::Tukey, 1.0f);
    double worst = 0.0;
    for (int k = 0; k < kStored; ++k) {
        worst = std::fmax(worst, std::fabs(static_cast<double>(hann.data()[k]) -
                                           static_cast<double>(tukeyFull.data()[k])));
    }
    INFO("worst " << worst);
    REQUIRE(worst <= 1.0e-6);

    const WindowTable& tukeyNone = bank().get(WindowType::Tukey, 0.0f);
    int notOne = 0;
    for (int k = 0; k < kStored; ++k) {
        if (tukeyNone.data()[k] != 1.0f) {
            ++notOne;
        }
    }
    REQUIRE(notOne == 0);
    REQUIRE(tukeyNone.sum() == kGridD);
    REQUIRE(tukeyNone.mean() == 1.0);
    REQUIRE(tukeyNone.rms() == 1.0);
}

TEST_CASE("Lanczos peaks at one and the corrected Gaussian ends at exactly zero")
{
    const WindowTable& lanczos = bank().get(WindowType::Lanczos, 0.0f);
    REQUIRE(lanczos.at(0.5f) == 1.0f);
    REQUIRE(lanczos.at(0.0f) == 0.0f);
    REQUIRE(lanczos.at(1.0f) == 0.0f);
    // sinc(2p - 1) is positive over the whole window.
    for (int k = 0; k <= kGrid; ++k) {
        REQUIRE(lanczos.at(gridPhase(k)) >= 0.0f);
    }

    // The corrected form (g(p) - g(0)) / (1 - g(0)) is exactly zero at both ends for every
    // sigma; the uncorrected Gaussian would leave 0.61 at sigma = 0.5.
    for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
        const WindowTable& gaussian = bank().get(WindowType::Gaussian, WindowBank::shapeValue(step));
        INFO("step " << step);
        REQUIRE(gaussian.at(0.0f) == 0.0f);
        REQUIRE(gaussian.at(1.0f) == 0.0f);
        REQUIRE(std::fabs(gaussian.at(0.5f) - 1.0f) <= 1.0e-6f);
    }
}

TEST_CASE("ReverseExponential mirrors Exponential")
{
    for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
        const float shape = WindowBank::shapeValue(step);
        const WindowTable& forward = bank().get(WindowType::Exponential, shape);
        const WindowTable& reverse = bank().get(WindowType::ReverseExponential, shape);
        double worst = 0.0;
        for (int k = 0; k <= kGrid; ++k) {
            worst = std::fmax(worst, std::fabs(static_cast<double>(forward.data()[k]) -
                                               static_cast<double>(reverse.data()[kGrid - k])));
        }
        INFO("step " << step << " worst " << worst);
        REQUIRE(worst <= 1.0e-6);
        // The statistics run over k in [0, N), the periodic (DFT-even) window, so mirroring
        // moves w(0) = 1 out of the sum and brings w(1) = 0 in: the two differ by exactly one.
        REQUIRE(std::fabs((forward.sum() - reverse.sum()) - 1.0) <= 1.0e-9);
        REQUIRE(std::fabs((forward.sumSquared() - reverse.sumSquared()) - 1.0) <= 1.0e-9);
    }
}

TEST_CASE("WindowTable::at clamps out-of-range and NaN phases into the table")
{
    // Exponential starts at 1 and ends at 0, so a clamp to the wrong end is visible.
    const WindowTable& table = bank().get(WindowType::Exponential, 1.0f);
    const float nan = std::numeric_limits<float>::quiet_NaN();

    REQUIRE(table.at(-0.5f) == table.at(0.0f));
    REQUIRE(table.at(-1.0e30f) == table.at(0.0f));
    REQUIRE(table.at(nan) == table.at(0.0f));
    REQUIRE(table.at(1.5f) == table.at(1.0f));
    REQUIRE(table.at(1.0e30f) == table.at(1.0f));
    REQUIRE(table.at(0.0f) == 1.0f);
    REQUIRE(table.at(1.0f) == 0.0f);

    // at(1.0f) reads the two guard entries, both equal to w(1).
    REQUIRE(table.at(1.0f) == table.at(std::nextafter(1.0f, 2.0f)));
    REQUIRE(table.data()[kGrid] == table.data()[kGrid + 1]);
    REQUIRE(table.size() == static_cast<std::size_t>(kGrid));

    // Every phase, however pathological, yields a finite value inside the window's range.
    for (const float phase : {-1.0e30f, -1.0f, -0.0f, 0.0f, 0.5f, 1.0f, 1.0f + 1.0e-7f, 2.0f, 1.0e30f}) {
        const float value = table.at(phase);
        REQUIRE(std::isfinite(value));
        REQUIRE(value >= 0.0f);
        REQUIRE(value <= 1.0f);
    }
    REQUIRE(std::isfinite(table.at(nan)));
    REQUIRE(std::isfinite(table.at(std::numeric_limits<float>::infinity())));
    REQUIRE(std::isfinite(table.at(-std::numeric_limits<float>::infinity())));
}

TEST_CASE("WindowTable statistics match a double recomputation over the periodic grid")
{
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
            const float shape = WindowBank::shapeValue(step);
            const WindowTable& table = bank().get(type, shape);
            double sum = 0.0;
            double sumSquared = 0.0;
            for (int k = 0; k < kGrid; ++k) {
                const double v = gridValue(type, shape, k);
                sum += v;
                sumSquared += v * v;
            }
            INFO(windowTypeName(type) << " step " << step);
            REQUIRE(relativeError(table.sum(), sum) <= 1.0e-9);
            REQUIRE(relativeError(table.sumSquared(), sumSquared) <= 1.0e-9);
            REQUIRE(relativeError(table.mean(), sum / kGridD) <= 1.0e-9);
            REQUIRE(relativeError(table.rms(), std::sqrt(sumSquared / kGridD)) <= 1.0e-9);
        }
    }
}

TEST_CASE("overlapAddGain reproduces the Hann COLA identities")
{
    const WindowTable& hann = bank().get(WindowType::Hann, 0.0f);

    // Hann at 50 % overlap sums to exactly 1.
    REQUIRE(std::fabs(overlapAddGain(hann, 1024, 512, false) - 1.0) <= 1.0e-5);
    REQUIRE(overlapAddDeviation(hann, 1024, 512, false) <= 1.0e-5);

    // 75 % overlap sums to 2 (OLA) and the squared window to 1.5 (WOLA).
    REQUIRE(std::fabs(overlapAddGain(hann, 1024, 256, false) - 2.0) <= 1.0e-5);
    REQUIRE(overlapAddDeviation(hann, 1024, 256, false) <= 1.0e-5);
    REQUIRE(std::fabs(overlapAddGain(hann, 1024, 256, true) - 1.5) <= 1.0e-5);
    REQUIRE(overlapAddDeviation(hann, 1024, 256, true) <= 1.0e-5);

    // The identities are properties of the window, not of the frame length.
    REQUIRE(std::fabs(overlapAddGain(hann, 512, 256, false) - 1.0) <= 1.0e-5);
    REQUIRE(std::fabs(overlapAddGain(hann, 2048, 512, false) - 2.0) <= 1.0e-5);

    // A rectangular window at hop = length is trivially unity, and at hop = length / 4 it is 4.
    const WindowTable& rectangular = bank().get(WindowType::Tukey, 0.0f);
    REQUIRE(std::fabs(overlapAddGain(rectangular, 1024, 1024, false) - 1.0) <= 1.0e-6);
    REQUIRE(std::fabs(overlapAddGain(rectangular, 1024, 256, false) - 4.0) <= 1.0e-6);
    REQUIRE(overlapAddDeviation(rectangular, 1024, 256, false) <= 1.0e-6);
}

TEST_CASE("WindowBank::index quantises and clamps the shape parameter")
{
    constexpr int kSteps = WindowBank::ShapeSteps;
    const auto stepOf = [](WindowType type, float shape) {
        return static_cast<int>(WindowBank::index(type, shape)) % kSteps;
    };
    const auto typeOf = [](WindowType type, float shape) {
        return static_cast<int>(WindowBank::index(type, shape)) / kSteps;
    };

    REQUIRE(stepOf(WindowType::Gaussian, 0.0f) == 0);
    REQUIRE(stepOf(WindowType::Gaussian, 1.0f) == 15);
    REQUIRE(stepOf(WindowType::Gaussian, 0.5f) == 8);
    // The boundary between step 0 and step 1 is at 0.5/15 = 0.03333...
    REQUIRE(stepOf(WindowType::Gaussian, 0.0333f) == 0);
    REQUIRE(stepOf(WindowType::Gaussian, 0.0334f) == 1);

    // Out-of-range and non-finite shapes clamp instead of indexing out of the table array.
    REQUIRE(stepOf(WindowType::Gaussian, -1.0f) == 0);
    REQUIRE(stepOf(WindowType::Gaussian, -1.0e30f) == 0);
    REQUIRE(stepOf(WindowType::Gaussian, 2.0f) == 15);
    REQUIRE(stepOf(WindowType::Gaussian, 1.0e30f) == 15);
    REQUIRE(stepOf(WindowType::Gaussian, std::numeric_limits<float>::quiet_NaN()) == 0);
    REQUIRE(stepOf(WindowType::Gaussian, std::numeric_limits<float>::infinity()) == 15);
    REQUIRE(stepOf(WindowType::Gaussian, -std::numeric_limits<float>::infinity()) == 0);

    // shapeValue(step) round-trips through index(), and the type occupies the high part.
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        for (int step = 0; step < kSteps; ++step) {
            const float shape = WindowBank::shapeValue(step);
            INFO(windowTypeName(type) << " step " << step);
            REQUIRE(stepOf(type, shape) == step);
            REQUIRE(typeOf(type, shape) == t);
            REQUIRE(WindowBank::index(type, shape) < WindowBank::IndexCount);
        }
    }
    REQUIRE(WindowBank::shapeValue(0) == 0.0f);
    REQUIRE(WindowBank::shapeValue(15) == 1.0f);
}

TEST_CASE("WindowBank shares one table across all shape steps of the unshaped types")
{
    int sharedTypes = 0;
    for (int t = 0; t < kWindowTypeCount; ++t) {
        const auto type = static_cast<WindowType>(t);
        std::array<const WindowTable*, WindowBank::ShapeSteps> addresses{};
        for (int step = 0; step < WindowBank::ShapeSteps; ++step) {
            const float shape = WindowBank::shapeValue(step);
            addresses[static_cast<std::size_t>(step)] = &bank().get(type, shape);
            // get() must be exactly table(index()), not a second lookup path.
            REQUIRE(&bank().get(type, shape) == &bank().table(WindowBank::index(type, shape)));
        }
        INFO(windowTypeName(type));
        if (isShapedWindow(type)) {
            int duplicates = 0;
            for (std::size_t a = 0; a < addresses.size(); ++a) {
                for (std::size_t b = a + 1; b < addresses.size(); ++b) {
                    if (addresses[a] == addresses[b]) {
                        ++duplicates;
                    }
                }
            }
            REQUIRE(duplicates == 0);
        } else {
            ++sharedTypes;
            int different = 0;
            for (const WindowTable* address : addresses) {
                if (address != addresses[0]) {
                    ++different;
                }
            }
            REQUIRE(different == 0);
        }
    }
    // Hann, Hamming, Blackman, BlackmanHarris, Triangle, Lanczos.
    REQUIRE(sharedTypes == 6);
    REQUIRE(WindowBank::TableCount == sharedTypes + (kWindowTypeCount - sharedTypes) * WindowBank::ShapeSteps);
    REQUIRE(WindowBank::IndexCount == kWindowTypeCount * WindowBank::ShapeSteps);
}

TEST_CASE("WindowBank::setBreakpointWindow rejects invalid points and keeps the previous table")
{
    WindowBank& editable = mutableBank();
    constexpr int kSlot = 3;
    const std::uint16_t slotIndex = WindowBank::index(WindowType::Breakpoint, WindowBank::shapeValue(kSlot));
    const WindowTable* const address = &editable.table(slotIndex);

    std::array<float, static_cast<std::size_t>(kStored)> before{};
    for (int k = 0; k < kStored; ++k) {
        before[static_cast<std::size_t>(k)] = address->data()[k];
    }
    const auto unchanged = [&before, address]() {
        for (int k = 0; k < kStored; ++k) {
            if (address->data()[k] != before[static_cast<std::size_t>(k)]) {
                return false;
            }
        }
        return true;
    };

    const float nan = std::numeric_limits<float>::quiet_NaN();
    const std::array<BreakPoint, 3> unsorted{BreakPoint{0.0f, 0.0f}, BreakPoint{0.8f, 1.0f},
                                             BreakPoint{0.4f, 1.0f}};
    const std::array<BreakPoint, 3> xTooLarge{BreakPoint{0.0f, 0.0f}, BreakPoint{1.5f, 1.0f},
                                              BreakPoint{1.0f, 0.0f}};
    const std::array<BreakPoint, 2> yNegative{BreakPoint{0.0f, -0.5f}, BreakPoint{1.0f, 1.0f}};
    const std::array<BreakPoint, 2> notFinite{BreakPoint{0.0f, 0.0f}, BreakPoint{nan, 1.0f}};
    const std::array<BreakPoint, 1> single{BreakPoint{0.0f, 1.0f}};

    // validateBreakPoints is the contract setBreakpointWindow enforces.
    REQUIRE_FALSE(validateBreakPoints(std::span<const BreakPoint>(unsorted)).ok());
    REQUIRE_FALSE(validateBreakPoints(std::span<const BreakPoint>(xTooLarge)).ok());
    REQUIRE_FALSE(validateBreakPoints(std::span<const BreakPoint>(yNegative)).ok());
    REQUIRE_FALSE(validateBreakPoints(std::span<const BreakPoint>(notFinite)).ok());
    REQUIRE_FALSE(validateBreakPoints(std::span<const BreakPoint>(single)).ok());
    REQUIRE(validateBreakPoints(WindowBank::defaultBreakpointWindow()).ok());

    {
        const Status rejected = editable.setBreakpointWindow(kSlot, std::span<const BreakPoint>(unsorted));
        REQUIRE_FALSE(rejected.ok());
        REQUIRE(rejected.error().is(keel::base::BaseError::InvalidArgument));
        REQUIRE(unchanged());
    }
    {
        const Status rejected = editable.setBreakpointWindow(kSlot, std::span<const BreakPoint>(xTooLarge));
        REQUIRE_FALSE(rejected.ok());
        REQUIRE(rejected.error().is(keel::base::BaseError::InvalidArgument));
        REQUIRE(unchanged());
    }
    {
        const Status rejected = editable.setBreakpointWindow(kSlot, std::span<const BreakPoint>(yNegative));
        REQUIRE_FALSE(rejected.ok());
        REQUIRE(unchanged());
    }
    {
        const Status rejected = editable.setBreakpointWindow(kSlot, std::span<const BreakPoint>(notFinite));
        REQUIRE_FALSE(rejected.ok());
        REQUIRE(unchanged());
    }
    {
        const Status rejected = editable.setBreakpointWindow(kSlot, std::span<const BreakPoint>(single));
        REQUIRE_FALSE(rejected.ok());
        REQUIRE(unchanged());
    }
    // Slots outside [0, ShapeSteps) are rejected before the points are even looked at.
    for (const int badSlot : {-1, WindowBank::ShapeSteps, 1000}) {
        const Status rejected = editable.setBreakpointWindow(badSlot, WindowBank::defaultBreakpointWindow());
        REQUIRE_FALSE(rejected.ok());
        REQUIRE(rejected.error().is(keel::base::BaseError::InvalidArgument));
    }
    REQUIRE(unchanged());

    // A valid replacement lands in the same table object and is tabulated from the new points.
    const std::array<BreakPoint, 3> triangle{BreakPoint{0.0f, 0.0f}, BreakPoint{0.5f, 1.0f},
                                             BreakPoint{1.0f, 0.0f}};
    REQUIRE(editable.setBreakpointWindow(kSlot, std::span<const BreakPoint>(triangle)).ok());
    REQUIRE(&editable.table(slotIndex) == address);
    REQUIRE_FALSE(unchanged());
    REQUIRE(address->at(0.5f) == 1.0f);
    REQUIRE(std::fabs(address->at(0.25f) - 0.5f) <= 1.0e-6f);
    REQUIRE(address->at(0.0f) == 0.0f);
    REQUIRE(address->at(1.0f) == 0.0f);
    double worst = 0.0;
    for (int k = 0; k <= kGrid; ++k) {
        const double reference =
            breakpointValue(std::span<const BreakPoint>(triangle), static_cast<double>(k) / kGridD);
        worst = std::fmax(worst, std::fabs(static_cast<double>(address->at(gridPhase(k))) - reference));
    }
    REQUIRE(worst <= 1.0e-6);

    // Only the edited slot changed.
    const WindowTable& neighbour =
        editable.get(WindowType::Breakpoint, WindowBank::shapeValue(kSlot + 1));
    REQUIRE(&neighbour != address);
    for (int k = 0; k < kStored; ++k) {
        REQUIRE(neighbour.data()[k] == before[static_cast<std::size_t>(k)]);
    }

    // Restore the shared bank so the remaining test cases see the default slot content again.
    REQUIRE(editable.setBreakpointWindow(kSlot, WindowBank::defaultBreakpointWindow()).ok());
    REQUIRE(unchanged());
}

TEST_CASE("WindowBank and WindowTable footprints account for the tabulated data")
{
    constexpr std::size_t kTableBytes = static_cast<std::size_t>(kStored) * sizeof(float);

    const WindowTable& hann = bank().get(WindowType::Hann, 0.0f);
    REQUIRE(hann.footprintBytes() >= kTableBytes);
    REQUIRE(hann.footprintBytes() <= 2 * kTableBytes);

    const std::size_t minimum = static_cast<std::size_t>(WindowBank::TableCount) * kTableBytes;
    REQUIRE(bank().footprintBytes() >= minimum);
    // The table objects themselves add a vector and four doubles apiece.
    REQUIRE(bank().footprintBytes() <=
            minimum + static_cast<std::size_t>(WindowBank::TableCount) * 256U + 4096U);

    // The reported footprint of a freshly built table matches what the allocation guard sees.
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    {
        const std::uint64_t before = keel::base::guard::allocationBytes();
        const WindowTable measured(WindowType::Blackman, 0.0f);
        const auto observed = static_cast<double>(keel::base::guard::allocationBytes() - before);
        const auto expected = static_cast<double>(measured.footprintBytes());
        REQUIRE(expected >= static_cast<double>(kTableBytes));
        REQUIRE(std::fabs(observed - expected) <= 0.05 * expected);
    }
}

TEST_CASE("WindowBank lookups are real-time safe while table construction is not")
{
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    SilentViolations silent;
    const WindowBank& prepared = bank();  // built before any scope opens

    // Both a single table and a whole bank allocate, so both must be reported.
    std::size_t tableViolations = 0;
    double builtSum = 0.0;
    {
        keel::testing::RealtimeProbe scope;
        const WindowTable built(WindowType::Hann, 0.0f);
        builtSum = built.sum();
        tableViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(tableViolations > 0);
    REQUIRE(builtSum > 500.0);  // Hann sums to N/2 = 512 over the periodic grid

    keel::testing::RealtimeProbe::reset();
    std::size_t bankViolations = 0;
    std::size_t bankFootprint = 0;
    {
        keel::testing::RealtimeProbe scope;
        const WindowBank builtBank;
        bankFootprint = builtBank.footprintBytes();
        bankViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(bankViolations > 0);
    REQUIRE(bankFootprint > 0);

    // index(), table() and at() are the whole real-time path.
    keel::testing::RealtimeProbe::reset();
    float sink = 0.0f;
    std::size_t lookupViolations = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 250000; ++i) {
            const auto type = static_cast<WindowType>(i % kWindowTypeCount);
            const float shape = static_cast<float>(i % 17) / 16.0f;
            const std::uint16_t index = WindowBank::index(type, shape);
            const WindowTable& table = prepared.table(index);
            sink += table.at(static_cast<float>(i % 2049) / 2048.0f);
            sink += prepared.get(type, shape).at(-0.25f);
            sink *= 0.5f;
        }
        lookupViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(lookupViolations == 0);
    REQUIRE(std::isfinite(sink));
}
