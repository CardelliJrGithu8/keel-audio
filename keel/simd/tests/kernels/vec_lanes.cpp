// Lane-level tests compiled once per instruction-set target (see keel/simd/module.cmake). Every
// test compares the vector implementation of this unit's target against plain scalar loops. The
// avx2 unit skips itself on machines without AVX2/FMA.

#include <keel/simd/dispatch.hpp>
#include <keel/simd/vec.hpp>
#include <keel/testing/test.hpp>

#include <cmath>
#include <cstdint>
#include <limits>

using namespace keel;

namespace {

// Deterministic pseudo-random data (LCG), identical in every target unit.
struct Lcg {
    uint32_t state;
    float next() noexcept {
        state = state * 1664525u + 1013904223u;
        return static_cast<float>(static_cast<int32_t>(state >> 8) - (1 << 23)) / static_cast<float>(1 << 20);
    }
};

bool targetUsable() noexcept {
#if KEEL_SIMD_TARGET_AVX2 && !defined(KEEL_SIMD_BASELINE_AVX2)
    return simd::isTargetSupported(simd::Target::Avx2);
#else
    return true;
#endif
}

template <int N>
KEEL_SIMD_ATTR void storeResult(const simd::Vec<float, N>& value, float* out) noexcept {
    value.store(out);
}

bool compareLanes(const float* actual, const float* expected, int n, float maxError, float& worst) noexcept {
    bool ok = true;
    for (int i = 0; i < n; ++i) {
        const float error = std::fabs(actual[i] - expected[i]);
        if (error > worst) {
            worst = error;
        }
        if (!(error <= maxError)) {
            ok = false;
        }
    }
    return ok;
}

template <int N>
KEEL_SIMD_ATTR bool runArithmetic(float maxError, float& worst) noexcept {
    using V = simd::Vec<float, N>;
    Lcg lcg{12345u};
    worst = 0.0f;
    bool ok = true;
    for (int round = 0; round < 64; ++round) {
        float a[static_cast<std::size_t>(N)];
        float b[static_cast<std::size_t>(N)];
        float c[static_cast<std::size_t>(N)];
        for (int i = 0; i < N; ++i) {
            a[i] = lcg.next();
            b[i] = lcg.next();
            c[i] = lcg.next();
        }
        const V va = V::load(a);
        const V vb = V::load(b);
        const V vc = V::load(c);
        constexpr int kOps = 12;
        float actual[kOps][static_cast<std::size_t>(N)];
        float expected[kOps][static_cast<std::size_t>(N)];
        storeResult<N>(va + vb, actual[0]);
        storeResult<N>(va - vb, actual[1]);
        storeResult<N>(va * vb, actual[2]);
        storeResult<N>(va / (simd::abs(vb) + V::broadcast(1.0f)), actual[3]);
        storeResult<N>(-va, actual[4]);
        storeResult<N>(simd::min(va, vb), actual[5]);
        storeResult<N>(simd::max(va, vb), actual[6]);
        storeResult<N>(simd::abs(va), actual[7]);
        storeResult<N>(simd::sqrt(simd::abs(va)), actual[8]);
        storeResult<N>(simd::fma(va, vb, vc), actual[9]);
        storeResult<N>(simd::floor(va), actual[10]);
        storeResult<N>(simd::round(va), actual[11]);
        for (int i = 0; i < N; ++i) {
            expected[0][i] = a[i] + b[i];
            expected[1][i] = a[i] - b[i];
            expected[2][i] = a[i] * b[i];
            expected[3][i] = a[i] / (std::fabs(b[i]) + 1.0f);
            expected[4][i] = -a[i];
            expected[5][i] = a[i] < b[i] ? a[i] : b[i];
            expected[6][i] = a[i] > b[i] ? a[i] : b[i];
            expected[7][i] = std::fabs(a[i]);
            expected[8][i] = std::sqrt(std::fabs(a[i]));
            expected[9][i] = a[i] * b[i] + c[i];
            expected[10][i] = std::floor(a[i]);
            expected[11][i] = std::nearbyint(a[i]);
        }
        for (int op = 0; op < kOps; ++op) {
            ok = compareLanes(actual[op], expected[op], N, maxError, worst) && ok;
        }
    }
    return ok;
}

template <int N>
KEEL_SIMD_ATTR bool runLoadsAndLanes() noexcept {
    using V = simd::Vec<float, N>;
    alignas(64) float source[static_cast<std::size_t>(N)];
    for (int i = 0; i < N; ++i) {
        source[i] = static_cast<float>(i) * 1.5f;
    }
    bool ok = true;
    float out[static_cast<std::size_t>(N)];
    V::loadAligned(source).store(out);
    for (int i = 0; i < N; ++i) {
        ok = ok && out[i] == source[i];
    }
    for (int count = 0; count <= N; ++count) {
        const V partial = V::loadPartial(source, count);
        for (int i = 0; i < N; ++i) {
            ok = ok && partial.lane(i) == (i < count ? source[i] : 0.0f);
        }
        float sink[static_cast<std::size_t>(N)];
        for (int i = 0; i < N; ++i) {
            sink[i] = -1.0f;
        }
        V::load(source).storePartial(sink, count);
        for (int i = 0; i < N; ++i) {
            ok = ok && sink[i] == (i < count ? source[i] : -1.0f);
        }
    }
    const V ramp = V::iota(2.0f, 0.5f);
    for (int i = 0; i < N; ++i) {
        ok = ok && ramp.lane(i) == 2.0f + 0.5f * static_cast<float>(i);
    }
    ok = ok && V::broadcast(3.0f).lane(N - 1) == 3.0f;
    ok = ok && V::zero().lane(0) == 0.0f;
    return ok;
}

template <int N>
KEEL_SIMD_ATTR bool runCompareSelectAndReductions() noexcept {
    using V = simd::Vec<float, N>;
    using M = simd::Mask<float, N>;
    float a[static_cast<std::size_t>(N)];
    float b[static_cast<std::size_t>(N)];
    for (int i = 0; i < N; ++i) {
        a[i] = static_cast<float>(i);
        b[i] = static_cast<float>(N - 1 - i);
    }
    const V va = V::load(a);
    const V vb = V::load(b);
    bool ok = true;
    const M lt = simd::lessThan(va, vb);
    const M ge = simd::greaterEqual(va, vb);
    int expectedLt = 0;
    for (int i = 0; i < N; ++i) {
        expectedLt |= (a[i] < b[i] ? 1 : 0) << i;
    }
    ok = ok && lt.bits() == expectedLt;
    ok = ok && ge.bits() == ((~expectedLt) & ((1 << N) - 1));
    ok = ok && (lt | ge).allTrue();
    ok = ok && !(lt & ge).any();
    ok = ok && (~lt).bits() == ge.bits();
    ok = ok && M::all(true).allTrue() && !M::all(false).any();
    ok = ok && simd::equal(va, va).allTrue();
    ok = ok && simd::lessEqual(va, va).allTrue() && !simd::greaterThan(va, va).any();
    const V chosen = simd::select(lt, va, vb); // elementwise min
    for (int i = 0; i < N; ++i) {
        ok = ok && chosen.lane(i) == (a[i] < b[i] ? a[i] : b[i]);
    }
    float sum = 0.0f;
    float mx = a[0];
    for (int i = 0; i < N; ++i) {
        sum += a[i];
        mx = a[i] > mx ? a[i] : mx;
    }
    ok = ok && simd::horizontalSum(va) == sum; // small integers: exact in any order
    ok = ok && simd::horizontalMax(va) == mx;
    return ok;
}

template <int N>
KEEL_SIMD_ATTR bool runInterleave() noexcept {
    using V = simd::Vec<float, N>;
    float left[static_cast<std::size_t>(N)];
    float right[static_cast<std::size_t>(N)];
    for (int i = 0; i < N; ++i) {
        left[i] = static_cast<float>(100 + i);
        right[i] = static_cast<float>(200 + i);
    }
    V lo;
    V hi;
    simd::interleave2(V::load(left), V::load(right), lo, hi);
    float packed[static_cast<std::size_t>(2 * N)];
    lo.store(packed);
    hi.store(packed + N);
    bool ok = true;
    for (int i = 0; i < N; ++i) {
        ok = ok && packed[2 * i] == left[i] && packed[2 * i + 1] == right[i];
    }
    V a;
    V b;
    simd::deinterleave2(lo, hi, a, b);
    for (int i = 0; i < N; ++i) {
        ok = ok && a.lane(i) == left[i] && b.lane(i) == right[i];
    }
    return ok;
}

template <int N>
KEEL_SIMD_ATTR bool runShuffles() noexcept {
    using V = simd::Vec<float, N>;
    float in[static_cast<std::size_t>(N)];
    for (int i = 0; i < N; ++i) {
        in[i] = static_cast<float>(10 + i);
    }
    const V swapped = simd::swapPairs(V::load(in));
    const V reversed = simd::reverseLanes(V::load(in));
    bool ok = true;
    for (int i = 0; i < N; ++i) {
        ok = ok && swapped.lane(i) == in[i ^ 1];
        ok = ok && reversed.lane(i) == in[N - 1 - i];
    }
    return ok;
}

template <int N>
KEEL_SIMD_ATTR bool runIntegers() noexcept {
    using I = simd::Vec<int32_t, N>;
    using V = simd::Vec<float, N>;
    int32_t a[static_cast<std::size_t>(N)];
    int32_t b[static_cast<std::size_t>(N)];
    for (int i = 0; i < N; ++i) {
        a[i] = 1000 - 37 * i;
        b[i] = 3 + i;
    }
    const I ia = I::load(a);
    const I ib = I::load(b);
    bool ok = true;
    for (int i = 0; i < N; ++i) {
        ok = ok && (ia + ib).lane(i) == a[i] + b[i];
        ok = ok && (ia - ib).lane(i) == a[i] - b[i];
        ok = ok && (ia * ib).lane(i) == a[i] * b[i];
        ok = ok && (ia & ib).lane(i) == (a[i] & b[i]);
        ok = ok && (ia | ib).lane(i) == (a[i] | b[i]);
        ok = ok && (ia ^ ib).lane(i) == (a[i] ^ b[i]);
        ok = ok && simd::shiftLeft<3>(ia).lane(i) == static_cast<int32_t>(static_cast<uint32_t>(a[i]) << 3);
        ok = ok && simd::shiftRightArithmetic<2>(ia).lane(i) == (a[i] >> 2);
    }
    const V floats = V::iota(-2.75f, 1.5f);
    const I truncated = simd::toIntTruncate(floats);
    for (int i = 0; i < N; ++i) {
        ok = ok && truncated.lane(i) == static_cast<int32_t>(-2.75f + 1.5f * static_cast<float>(i));
    }
    const V back = simd::toFloat(ia);
    for (int i = 0; i < N; ++i) {
        ok = ok && back.lane(i) == static_cast<float>(a[i]);
    }
    ok = ok && I::iota(5, 2).lane(N - 1) == 5 + 2 * (N - 1);
    ok = ok && I::broadcast(-4).lane(0) == -4;
    return ok;
}

} // namespace

namespace {

/// Doubles: arithmetic, floor, the conversions to int32 and float and back, compares and select.
KEEL_SIMD_ATTR bool runDoubles(double& worst) noexcept {
    using D = simd::Vec<double, 4>;
    using F = simd::Vec<float, 4>;
    Lcg random{0x5eed5eedu};
    bool ok = true;
    for (int round = 0; round < 64; ++round) {
        double a[4];
        double b[4];
        float f[4];
        for (int i = 0; i < 4; ++i) {
            a[i] = static_cast<double>(random.next()) * 1.0e6 + static_cast<double>(random.next());
            b[i] = static_cast<double>(random.next()) * 3.0;
            f[i] = random.next();
        }
        a[round & 3] = -a[round & 3];
        const D va = D::load(a);
        const D vb = D::load(b);
        double out[4];
        (va + vb).store(out);
        for (int i = 0; i < 4; ++i) {
            ok = ok && out[i] == a[i] + b[i];
        }
        (va * vb).store(out);
        for (int i = 0; i < 4; ++i) {
            ok = ok && out[i] == a[i] * b[i];
        }
        (va - vb).store(out);
        for (int i = 0; i < 4; ++i) {
            ok = ok && out[i] == a[i] - b[i];
        }
        simd::floor(va).store(out);
        for (int i = 0; i < 4; ++i) {
            ok = ok && out[i] == std::floor(a[i]);
            worst = std::fabs(out[i] - std::floor(a[i])) > worst ? std::fabs(out[i] - std::floor(a[i])) : worst;
        }
        simd::min(va, vb).store(out);
        for (int i = 0; i < 4; ++i) {
            ok = ok && out[i] == (a[i] < b[i] ? a[i] : b[i]);
        }
        const simd::Vec<int32_t, 4> truncated = simd::toInt32(simd::floor(va));
        const F narrowed = simd::toFloat(va);
        const D widened = simd::toDouble(F::load(f));
        for (int i = 0; i < 4; ++i) {
            ok = ok && truncated.lane(i) == static_cast<int32_t>(std::floor(a[i]));
            ok = ok && narrowed.lane(i) == static_cast<float>(a[i]);
            ok = ok && widened.lane(i) == static_cast<double>(f[i]);
        }
        const simd::Mask<double, 4> less = simd::lessThan(va, vb);
        const D chosen = simd::select(less, va, vb);
        int bits = 0;
        for (int i = 0; i < 4; ++i) {
            ok = ok && chosen.lane(i) == (a[i] < b[i] ? a[i] : b[i]);
            bits |= (a[i] < b[i] ? 1 : 0) << i;
        }
        ok = ok && less.bits() == bits;
        ok = ok && (simd::greaterEqual(va, vb) & ~less).bits() == ((~bits) & 0xF);
        ok = ok && simd::lessEqual(va, va).allTrue();
    }
#if KEEL_SIMD_X86
    ok = ok && simd::toInt32(D::broadcast(3.0e9)).lane(0) == INT32_MIN; // out of range: the x86 value, which nothing may depend on
#endif
    // toInt32Wrapped: a whole number modulo 2^32, where toInt32 saturates.
    const double wholes[8] = {0.0, -1.0, 2147483647.0, 2147483648.0, 2147495993.0, 6442450949.0, -2147483649.0, -1.0e12};
    for (int base = 0; base < 8; base += 4) {
        const simd::Vec<int32_t, 4> wrapped = simd::toInt32Wrapped(D::load(wholes + base));
        for (int i = 0; i < 4; ++i) {
            ok = ok && wrapped.lane(i) == static_cast<int32_t>(static_cast<uint32_t>(static_cast<int64_t>(wholes[base + i])));
        }
    }
    ok = ok && simd::toInt32Wrapped(D::broadcast(2147495993.0)).lane(2) == static_cast<int32_t>(0x80003039u); // 2^31 + 12345
    ok = ok && D::fromLanes(1.0, 2.0, 3.0, 4.0).lane(3) == 4.0;
    return ok;
}

/// The rules vec.hpp states in words, at the values where implementations part: what min and max do
/// with a NaN, the order of a horizontal sum, and the eight lanes of iota.
KEEL_SIMD_ATTR bool runStatedRules() noexcept {
    using F4 = simd::Vec<float, 4>;
    using F8 = simd::Vec<float, 8>;
    using D = simd::Vec<double, 4>;
    bool ok = true;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    // min(a, b) is a < b ? a : b; max(a, b) is a > b ? a : b: a NaN in a gives b, a NaN in b gives b.
    const float a4[4] = {nan, 1.0f, -0.0f, 5.0f};
    const float b4[4] = {3.0f, nan, 0.0f, 2.0f};
    const F4 low = simd::min(F4::load(a4), F4::load(b4));
    const F4 high = simd::max(F4::load(a4), F4::load(b4));
    ok = ok && low.lane(0) == 3.0f && high.lane(0) == 3.0f;                 // NaN in a: b
    ok = ok && low.lane(1) != low.lane(1) && high.lane(1) != high.lane(1); // NaN in b: b, which is the NaN
    ok = ok && low.lane(3) == 2.0f && high.lane(3) == 5.0f;
    const F8 low8 = simd::min(F8::broadcast(nan), F8::broadcast(7.0f));
    const F8 high8 = simd::max(F8::broadcast(nan), F8::broadcast(-7.0f));
    for (int i = 0; i < 8; ++i) {
        ok = ok && low8.lane(i) == 7.0f && high8.lane(i) == -7.0f;
    }
    const double dnan = std::numeric_limits<double>::quiet_NaN();
    const D clamped = simd::min(simd::max(D::broadcast(dnan), D::broadcast(-2.0)), D::broadcast(2.0)); // a kernel's clamp
    for (int i = 0; i < 4; ++i) {
        ok = ok && clamped.lane(i) == -2.0;
    }
    // Horizontal sums, with lanes chosen so that every other order gives another value.
    const float s4[4] = {1.0e8f, 1.0f, -1.0e8f, 1.0f};
    ok = ok && simd::horizontalSum(F4::load(s4)) == (s4[0] + s4[1]) + (s4[2] + s4[3]); // 0; (l0 + l2) + (l1 + l3) is 2
    const float s8[8] = {1.0e8f, -1.0e8f, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f};
    ok = ok && simd::horizontalSum(F8::load(s8)) == ((s8[0] + s8[4]) + (s8[1] + s8[5])) + ((s8[2] + s8[6]) + (s8[3] + s8[7])); // 0; half by half is 2
    // iota: lane k is start + k * step, the same bits on every target.
    const float start = -0.26008967f;
    const float step = 0.0020784007f;
    const F8 ramp = F8::iota(start, step);
    for (int i = 0; i < 8; ++i) {
        ok = ok && ramp.lane(i) == start + static_cast<float>(i) * step;
    }
    return ok;
}

/// Gathers: from one table, and from one table per lane.
template <int N>
KEEL_SIMD_ATTR bool runGathers() noexcept {
    using I = simd::Vec<int32_t, N>;
    float tableA[64];
    float tableB[64];
    for (int i = 0; i < 64; ++i) {
        tableA[i] = static_cast<float>(i) * 0.5f;
        tableB[i] = 100.0f - static_cast<float>(i);
    }
    int32_t index[static_cast<std::size_t>(N)];
    const float* bases[static_cast<std::size_t>(N)];
    for (int i = 0; i < N; ++i) {
        index[i] = (i * 37 + 5) % 64;
        bases[i] = (i & 1) != 0 ? tableB : tableA;
    }
    const simd::Vec<float, N> common = simd::gather(tableA, I::load(index));
    const simd::Vec<float, N> perLane = simd::gatherLanes(bases, I::load(index));
    bool ok = true;
    for (int i = 0; i < N; ++i) {
        ok = ok && common.lane(i) == tableA[index[i]];
        ok = ok && perLane.lane(i) == bases[i][index[i]];
    }
    return ok;
}

} // namespace

#define KEEL_LANE_TEST(name) KEEL_TEST_EXPANDED(KEEL_SIMD_TARGET_SUFFIX(name))

KEEL_LANE_TEST(vec_double4_and_gathers) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    double worst = 0.0;
    KEEL_CHECK(runDoubles(worst));
    KEEL_CHECK(runGathers<4>());
    KEEL_CHECK(runGathers<8>());
}

KEEL_LANE_TEST(vec_rules_stated_in_words_hold_where_implementations_part) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runStatedRules());
}

KEEL_LANE_TEST(vec4_arithmetic) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    float worst = 0.0f;
    KEEL_CHECK(runArithmetic<4>(1.0e-4f, worst));
}

KEEL_LANE_TEST(vec8_arithmetic) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    float worst = 0.0f;
    KEEL_CHECK(runArithmetic<8>(1.0e-4f, worst));
}

KEEL_LANE_TEST(vec4_loads_lanes) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runLoadsAndLanes<4>());
}

KEEL_LANE_TEST(vec8_loads_lanes) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runLoadsAndLanes<8>());
}

KEEL_LANE_TEST(vec4_compare_select_reduce) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runCompareSelectAndReductions<4>());
}

KEEL_LANE_TEST(vec8_compare_select_reduce) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runCompareSelectAndReductions<8>());
}

KEEL_LANE_TEST(vec4_interleave) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runInterleave<4>());
}

KEEL_LANE_TEST(vec8_interleave) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runInterleave<8>());
}

KEEL_LANE_TEST(vec4_shuffles) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runShuffles<4>());
}

KEEL_LANE_TEST(vec8_shuffles) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runShuffles<8>());
}

KEEL_LANE_TEST(int_vectors) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
    KEEL_CHECK(runIntegers<4>());
    KEEL_CHECK(runIntegers<8>());
}

KEEL_LANE_TEST(native_lane_count) {
    if (!targetUsable()) {
        KEEL_SKIP("target not supported on this CPU");
    }
#if KEEL_SIMD_TARGET_AVX2
    KEEL_CHECK_EQ(simd::kNativeLanes, 8);
#else
    KEEL_CHECK_EQ(simd::kNativeLanes, 4);
#endif
}
