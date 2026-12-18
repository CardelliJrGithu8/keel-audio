// The lanes of AllpassLanes (keel/dsp/allpass_runs.hpp), compiled once per instruction-set target
// (keel_add_simd_kernels): four lanes in one AVX2 vector, or two SSE4.1 vectors of two on the baseline.
// Each lane does AllpassRuns::tick's operations in its order, so each returns the scalar edition's bits,
// and no multiply-add is fused here even where the target has FMA (KEEL_NO_CONTRACT);
// tests/allpass_runs_test.cpp holds both targets to the bits of a general biquad cascade and to each other.

#include <keel/dsp/allpass_runs.hpp>
#include <keel/simd/vec.hpp>

#include <cstddef>

namespace keel::dsp::detail::KEEL_SIMD_TARGET_NAME {

#if KEEL_SIMD_TARGET_AVX2

KEEL_SIMD_ATTR void allpassTick(const AllpassSection* sections, std::size_t count, double* s1, double* s2,
                                double* lanes) noexcept KEEL_RT {
    KEEL_NO_CONTRACT
    using V = simd::Vec<double, 4>;
    V v = V::load(lanes);
    for (std::size_t k = 0; k < count; ++k, s1 += 4, s2 += 4) {
        const V a1 = V::broadcast(sections[k].a1);
        const V a2 = V::broadcast(sections[k].a2);
        const V y = a2 * v + V::load(s1);
        (a1 * v - a1 * y + V::load(s2)).store(s1);
        (v - a2 * y).store(s2);
        v = y;
    }
    v.store(lanes);
    simd::finishKernel();
}

#else

void allpassTick(const AllpassSection* sections, std::size_t count, double* s1, double* s2,
                 double* lanes) noexcept KEEL_RT {
    KEEL_NO_CONTRACT
    using V = simd::Vec<double, 2>;
    V low = V::load(lanes);
    V high = V::load(lanes + 2);
    for (std::size_t k = 0; k < count; ++k, s1 += 4, s2 += 4) {
        const V a1 = V::broadcast(sections[k].a1);
        const V a2 = V::broadcast(sections[k].a2);
        const V yLow = a2 * low + V::load(s1);
        const V yHigh = a2 * high + V::load(s1 + 2);
        (a1 * low - a1 * yLow + V::load(s2)).store(s1);
        (a1 * high - a1 * yHigh + V::load(s2 + 2)).store(s1 + 2);
        (low - a2 * yLow).store(s2);
        (high - a2 * yHigh).store(s2 + 2);
        low = yLow;
        high = yHigh;
    }
    low.store(lanes);
    high.store(lanes + 2);
}

#endif

} // namespace keel::dsp::detail::KEEL_SIMD_TARGET_NAME
