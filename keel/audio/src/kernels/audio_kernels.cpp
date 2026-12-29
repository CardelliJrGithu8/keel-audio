// Audio kernels, compiled once per instruction-set target (keel_add_simd_kernels). Everything
// below lives in keel::audio::detail::<target>; the dispatcher in ../kernels.cpp selects a table.

#include <keel/audio/detail/kernels.hpp>
#include <keel/audio/ops.hpp> // integerCode: the one float-to-integer rule (docs/AUDIO_FILES.md section 8)
#include <keel/simd/vec.hpp>

#include <cfloat>
#include <cmath>
#include <cstring>

namespace keel::audio::detail::KEEL_SIMD_TARGET_NAME {

using V = simd::Vec<float, simd::kNativeLanes>;
constexpr uint32_t kLanes = static_cast<uint32_t>(V::kLanes);

KEEL_SIMD_ATTR void fill(float* dst, uint32_t n, float value) noexcept KEEL_RT {
    const V v = V::broadcast(value);
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        v.store(dst + i);
    }
    v.storePartial(dst + i, static_cast<int>(n - i));
    simd::finishKernel();
}

void copy(float* dst, const float* src, uint32_t n) noexcept KEEL_RT {
    if (n != 0) {
        std::memcpy(dst, src, sizeof(float) * n);
    }
}

// A product and a sum, in the body as in the tail. Until 2026-11-12 the body was one fused operation
// (on the avx2 target and on NEON) and the tail was not, so for a gain that is not a power of two a
// frame's last bit depended on whether the host's block cut put it in a body or in a tail (RS-12b),
// and the two x86 targets differed.
KEEL_SIMD_ATTR void addScaled(float* dst, const float* src, uint32_t n, float gain) noexcept KEEL_RT {
    const V g = V::broadcast(gain);
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        (V::load(dst + i) + V::load(src + i) * g).store(dst + i);
    }
    for (; i < n; ++i) {
        dst[i] += src[i] * gain;
    }
    simd::finishKernel();
}

KEEL_SIMD_ATTR void scale(float* dst, uint32_t n, float gain) noexcept KEEL_RT {
    const V g = V::broadcast(gain);
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        (V::load(dst + i) * g).store(dst + i);
    }
    for (; i < n; ++i) {
        dst[i] *= gain;
    }
    simd::finishKernel();
}

/// Frame i is multiplied by from + step * i with step = (to - from) / n, so the next block starts
/// exactly at `to`. The body computes the gain from the frame's index as the tail does (the index is
/// exact in float below 2^24 frames a call). Until 2026-11-12 the body added step * lanes again and
/// again: its error grew with the length (at 65 541 frames a gain above the target, then a step
/// back), the body and the tail disagreed where they met, and four lanes disagreed with eight.
KEEL_SIMD_ATTR void ramp(float* dst, uint32_t n, float from, float to) noexcept KEEL_RT {
    if (n == 0) {
        return;
    }
    const float step = (to - from) / static_cast<float>(n);
    const V first = V::broadcast(from);
    const V slope = V::broadcast(step);
    const V lanes = V::broadcast(static_cast<float>(kLanes));
    V index = V::iota(0.0f, 1.0f);
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        (V::load(dst + i) * (first + slope * index)).store(dst + i);
        index = index + lanes;
    }
    for (; i < n; ++i) {
        dst[i] *= from + step * static_cast<float>(i);
    }
    simd::finishKernel();
}

KEEL_SIMD_ATTR float peak(const float* src, uint32_t n) noexcept KEEL_RT {
    V m = V::zero();
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        m = simd::max(m, simd::abs(V::load(src + i)));
    }
    m = simd::max(m, simd::abs(V::loadPartial(src + i, static_cast<int>(n - i))));
    const float result = simd::horizontalMax(m);
    simd::finishKernel();
    return result;
}

/// Fixed accumulation order per target: lane-wise partial sums, reduced with the vector tree.
KEEL_SIMD_ATTR float sumSquares(const float* src, uint32_t n) noexcept KEEL_RT {
    V acc = V::zero();
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        const V v = V::load(src + i);
        acc = simd::fma(v, v, acc);
    }
    const V tail = V::loadPartial(src + i, static_cast<int>(n - i));
    acc = simd::fma(tail, tail, acc);
    const float result = simd::horizontalSum(acc);
    simd::finishKernel();
    return result;
}

KEEL_SIMD_ATTR bool isFinite(const float* src, uint32_t n) noexcept KEEL_RT {
    const V limit = V::broadcast(FLT_MAX);
    bool finite = true;
    uint32_t i = 0;
    for (; i + kLanes <= n && finite; i += kLanes) {
        finite = simd::lessEqual(simd::abs(V::load(src + i)), limit).allTrue();
    }
    if (finite && i < n) {
        finite = simd::lessEqual(simd::abs(V::loadPartial(src + i, static_cast<int>(n - i))), limit).allTrue();
    }
    simd::finishKernel();
    return finite;
}

KEEL_SIMD_ATTR void interleave2(const float* left, const float* right, float* out, uint32_t n) noexcept KEEL_RT {
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        V lo;
        V hi;
        simd::interleave2(V::load(left + i), V::load(right + i), lo, hi);
        lo.store(out + 2 * i);
        hi.store(out + 2 * i + kLanes);
    }
    for (; i < n; ++i) {
        out[2 * i] = left[i];
        out[2 * i + 1] = right[i];
    }
    simd::finishKernel();
}

KEEL_SIMD_ATTR void deinterleave2(const float* in, float* left, float* right, uint32_t n) noexcept KEEL_RT {
    uint32_t i = 0;
    for (; i + kLanes <= n; i += kLanes) {
        V a;
        V b;
        simd::deinterleave2(V::load(in + 2 * i), V::load(in + 2 * i + kLanes), a, b);
        a.store(left + i);
        b.store(right + i);
    }
    for (; i < n; ++i) {
        left[i] = in[2 * i];
        right[i] = in[2 * i + 1];
    }
    simd::finishKernel();
}

void int16ToFloat(const int16_t* src, float* dst, uint32_t n) noexcept KEEL_RT {
    constexpr float kScale = 1.0f / 32768.0f;
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = static_cast<float>(src[i]) * kScale;
    }
}

void floatToInt16(const float* src, int16_t* dst, uint32_t n) noexcept KEEL_RT {
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = static_cast<int16_t>(integerCode(src[i], 32768.0));
    }
}

void int32ToFloat(const int32_t* src, float* dst, uint32_t n) noexcept KEEL_RT {
    constexpr float kScale = 1.0f / 2147483648.0f;
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = static_cast<float>(src[i]) * kScale;
    }
}

void floatToInt32(const float* src, int32_t* dst, uint32_t n) noexcept KEEL_RT {
    for (uint32_t i = 0; i < n; ++i) {
        dst[i] = integerCode(src[i], 2147483648.0);
    }
}

const Kernels kTable{
    &fill,       &copy,         &addScaled,     &scale,        &ramp,         &peak,          &sumSquares,
    &isFinite,   &interleave2,  &deinterleave2, &int16ToFloat, &floatToInt16, &int32ToFloat,  &floatToInt32,
    KEEL_SIMD_TARGET_STRING,
};

const Kernels& table() noexcept KEEL_RT { return kTable; }

} // namespace keel::audio::detail::KEEL_SIMD_TARGET_NAME
