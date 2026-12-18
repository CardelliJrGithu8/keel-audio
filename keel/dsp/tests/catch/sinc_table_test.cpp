#include <keel/dsp/sinc_table.hpp>

#include <keel/testing/realtime_check.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/rt_guard.hpp>
#include <keel/dsp/interpolation.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using keel::testing::RealtimeProbe;
using keel::dsp::SincTable;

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

/// Tables built once per test binary, outside any keel::testing::RealtimeProbe.
struct Tables {
    explicit Tables(const keel::base::NonRealtime& nrt) : sinc8(nrt, 8), sinc16(nrt, 16) {}
    SincTable sinc8;
    SincTable sinc16;
};

const Tables& tables()
{
    static const Tables instance{keel::base::NonRealtime{}};
    return instance;
}

[[nodiscard]] double rowSum(const SincTable& table, int row)
{
    double s = 0.0;
    for (int k = 0; k < table.taps(); ++k) {
        s += static_cast<double>(table.row(row)[static_cast<std::size_t>(k)]);
    }
    return s;
}

[[nodiscard]] float floatRowSum(const SincTable& table, int row)
{
    float s = 0.0f;
    for (int k = 0; k < table.taps(); ++k) {
        s += table.row(row)[static_cast<std::size_t>(k)];
    }
    return s;
}

}  // namespace

TEST_CASE("SincTable geometry and accessors")
{
    const SincTable& t8 = tables().sinc8;
    const SincTable& t16 = tables().sinc16;
    REQUIRE(t8.taps() == 8);
    REQUIRE(t16.taps() == 16);
    REQUIRE(t8.oversample() == 512);
    REQUIRE(t16.oversample() == 512);
    REQUIRE(t8.rows() == 514);
    REQUIRE(t16.rows() == 514);
    REQUIRE(t8.kaiserBeta() == 5.5);
    REQUIRE(t16.kaiserBeta() == 8.5);
    REQUIRE(t8.cutoff() == 1.0);
    REQUIRE(SincTable::defaultKaiserBeta(8) == 5.5);
    REQUIRE(SincTable::defaultKaiserBeta(16) == 8.5);
    // Rows are contiguous and row 0 is 64-byte aligned for future SIMD row loads.
    REQUIRE(t16.row(1) == t16.row(0) + 16);
    REQUIRE(t16.row(513) == t16.row(0) + 513 * 16);
    REQUIRE(reinterpret_cast<std::uintptr_t>(t16.row(0)) % 64 == 0);
    REQUIRE(reinterpret_cast<std::uintptr_t>(t8.row(0)) % 64 == 0);
}

TEST_CASE("SincTable row 0 is the exact delta and every row sums to one")
{
    for (const SincTable* table : {&tables().sinc8, &tables().sinc16}) {
        const int n = table->taps();
        const int centre = n / 2 - 1;
        for (int k = 0; k < n; ++k) {
            const float expected = (k == centre) ? 1.0f : 0.0f;
            REQUIRE(table->row(0)[static_cast<std::size_t>(k)] == expected);
        }
        double worstDouble = 0.0;
        float worstFloat = 0.0f;
        for (int p = 0; p < table->rows(); ++p) {
            worstDouble = std::fmax(worstDouble, std::fabs(rowSum(*table, p) - 1.0));
            worstFloat = std::fmax(worstFloat, std::fabs(floatRowSum(*table, p) - 1.0f));
        }
        REQUIRE(worstDouble <= 1.0e-7);
        REQUIRE(worstFloat <= 3.0e-7f);
    }
}

TEST_CASE("SincTable row R equals row 0 shifted by one tap and rows R, R+1 are addressable")
{
    for (const SincTable* table : {&tables().sinc8, &tables().sinc16}) {
        const int n = table->taps();
        const int r = table->oversample();
        for (int k = 0; k + 1 < n; ++k) {
            const float shifted = table->row(r)[static_cast<std::size_t>(k) + 1];
            const float base = table->row(0)[static_cast<std::size_t>(k)];
            REQUIRE(std::fabs(shifted - base) <= 1.0e-7f);
        }
        REQUIRE(table->row(r)[0] == 0.0f);
        // Row R + 1 (phase 1 + 1/R) exists, is finite and sums to one like every other row.
        for (int k = 0; k < n; ++k) {
            REQUIRE(std::isfinite(table->row(r + 1)[static_cast<std::size_t>(k)]));
        }
        REQUIRE(std::fabs(rowSum(*table, r + 1) - 1.0) <= 1.0e-7);
        // Row R + 1 is row 1 shifted by one tap (both have residual phase 1/R), but only
        // approximately: row R + 1's window drops row 1's outermost tap (|u| >= 1 there) and
        // every row is normalised to unit sum independently, so the two differ by that tap's
        // share of the sum. Measured 1.2e-5; the tolerance allows a small margin.
        for (int k = 0; k + 1 < n; ++k) {
            const float shifted = table->row(r + 1)[static_cast<std::size_t>(k) + 1];
            const float base = table->row(1)[static_cast<std::size_t>(k)];
            REQUIRE(std::fabs(shifted - base) <= 5.0e-5f);
        }
    }
}

TEST_CASE("SincTable kernels are symmetric about the read position")
{
    // Phase 0.5 is equidistant from taps half-1 and half; the kernel is symmetric there.
    const SincTable& t16 = tables().sinc16;
    const float* mid = t16.row(256);
    for (int k = 0; k < 8; ++k) {
        REQUIRE(std::fabs(mid[static_cast<std::size_t>(k)] - mid[static_cast<std::size_t>(15 - k)]) <= 1.0e-7f);
    }
    // Phase p and phase R - p mirror each other one tap apart.
    for (int p = 1; p < 512; ++p) {
        const float* a = t16.row(p);
        const float* b = t16.row(512 - p);
        for (int k = 0; k < 16; ++k) {
            REQUIRE(std::fabs(a[static_cast<std::size_t>(k)] - b[static_cast<std::size_t>(15 - k)]) <= 2.0e-7f);
        }
    }
}

TEST_CASE("SincTable reduced cutoff and custom parameters build normalised rows")
{
    const keel::base::NonRealtime nrt;
    const SincTable half(nrt, 16, 64, 8.5, 0.5);
    REQUIRE(half.cutoff() == 0.5);
    REQUIRE(half.oversample() == 64);
    REQUIRE(half.rows() == 66);
    for (int p = 0; p < half.rows(); ++p) {
        REQUIRE(std::fabs(rowSum(half, p) - 1.0) <= 1.0e-7);
    }
    // Half-band kernel: the centre tap of row 0 is well below 1 (energy spread to neighbours).
    REQUIRE(half.row(0)[7] < 0.9f);
    REQUIRE(half.row(0)[7] > 0.3f);
}

TEST_CASE("SincTable copies and moves preserve the rows")
{
    const keel::base::NonRealtime nrt;
    const SincTable& original = tables().sinc16;
    SincTable copy(original);
    REQUIRE(copy.taps() == 16);
    REQUIRE(copy.rows() == original.rows());
    REQUIRE(reinterpret_cast<std::uintptr_t>(copy.row(0)) % 64 == 0);
    for (int p = 0; p < copy.rows(); ++p) {
        for (int k = 0; k < 16; ++k) {
            REQUIRE(copy.row(p)[static_cast<std::size_t>(k)] == original.row(p)[static_cast<std::size_t>(k)]);
        }
    }
    const float* rowsBeforeMove = copy.row(0);
    SincTable moved(std::move(copy));
    REQUIRE(moved.row(0) == rowsBeforeMove);
    REQUIRE(moved.taps() == 16);
    SincTable assigned(nrt, 8, 16);
    assigned = original;
    REQUIRE(assigned.taps() == 16);
    REQUIRE(assigned.row(0)[7] == 1.0f);
    assigned = std::move(moved);
    REQUIRE(assigned.row(0) == rowsBeforeMove);
}

TEST_CASE("SincTable construction violates under keel::testing::RealtimeProbe while reads do not")
{
    const keel::base::NonRealtime nrt;
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    SilentViolations silent;
    const SincTable& t16 = tables().sinc16;  // built before the scope
    const SincTable& t8 = tables().sinc8;

    std::size_t constructionViolations = 0;
    {
        keel::testing::RealtimeProbe scope;
        const SincTable built(nrt, 8, 64);  // the token was built before the scope
        constructionViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(constructionViolations > 0);

    keel::testing::RealtimeProbe::reset();
    std::vector<float> data(64);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<float>(i % 7) * 0.125f;
    }
    const keel::dsp::interp::Sinc16 s16(t16);
    const keel::dsp::interp::Sinc8 s8(t8);
    float sink = 0.0f;
    std::size_t readViolations = 0;
    {
        keel::testing::RealtimeProbe scope;
        for (int i = 0; i < 100000; ++i) {
            const double pos = 16.0 + static_cast<double>(i % 1000) * 0.0173;
            sink += s16.read(data.data(), pos) + s8.read(data.data(), pos);
            sink += t16.row(i % 514)[static_cast<std::size_t>(i % 16)];
        }
        readViolations = keel::testing::RealtimeProbe::violations();
    }
    REQUIRE(readViolations == 0);
    REQUIRE(std::isfinite(sink));
}

TEST_CASE("SincTable footprint matches the allocation guard within 5 %")
{
    const keel::base::NonRealtime nrt;
    // Construction allocates once per table, so the bytes requested during construction are
    // the live footprint.
    if (!keel::base::guard::isCompiledIn()) {
        SKIP("allocation guard is compiled into Guarded test executables only");
    }
    const std::uint64_t before = keel::base::guard::allocationBytes();
    const SincTable table(nrt, 16);
    const auto measured = static_cast<double>(keel::base::guard::allocationBytes() - before);
    const auto expected = static_cast<double>(table.footprintBytes());
    REQUIRE(expected >= 514.0 * 16.0 * 4.0);
    REQUIRE(std::fabs(measured - expected) <= 0.05 * expected);
}

// The forms without a token are deprecated for one release (docs/SDK.md §5); this test is their only caller.
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif
TEST_CASE("SincTable constructors without a token, deprecated, build the same rows")
{
    const keel::base::NonRealtime nrt;
    const SincTable current(nrt, 8, 64);
    const SincTable deprecated(8, 64);
    const SincTable currentCustom(nrt, 16, 32, 7.0, 0.8);
    const SincTable deprecatedCustom(16, 32, 7.0, 0.8);
    REQUIRE(deprecated.rows() == current.rows());
    REQUIRE(deprecatedCustom.rows() == currentCustom.rows());
    for (int p = 0; p < current.rows(); ++p) {
        for (int k = 0; k < 8; ++k) {
            REQUIRE(deprecated.row(p)[static_cast<std::size_t>(k)] == current.row(p)[static_cast<std::size_t>(k)]);
        }
    }
    for (int p = 0; p < currentCustom.rows(); ++p) {
        for (int k = 0; k < 16; ++k) {
            REQUIRE(deprecatedCustom.row(p)[static_cast<std::size_t>(k)] ==
                    currentCustom.row(p)[static_cast<std::size_t>(k)]);
        }
    }
}
#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif
