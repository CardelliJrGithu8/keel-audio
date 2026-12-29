#pragma once

// keel:fragment <keel/simd/vec.hpp>
// ARM64 NEON implementations of Vec<float, 4>, Vec<int32_t, 4> and Vec<double, 2>. Vec<float, 8>
// and Vec<double, 4> are the pairs from vec_pair.hpp; gathers are lane loads. Included by vec.hpp
// only. Not yet exercised on hardware, and not compiled by any build here: the changes of 2026-11-12
// (min and max by compare and select, the order of horizontalSum, toInt32WrappedPair) were made by
// reading, to bring this file to the rules vec.hpp states, and are NOT VERIFIED.

#include <keel/simd/target.hpp>

#include <arm_neon.h>

#include <cstdint>
#include <cstring>

KEEL_SIMD_NAMESPACE_BEGIN

template <>
struct Mask<float, 4> {
    static constexpr int kLanes = 4;
    uint32x4_t m;

    KEEL_SIMD_INLINE Mask() noexcept : m(vdupq_n_u32(0)) {}
    KEEL_SIMD_INLINE explicit Mask(uint32x4_t value) noexcept : m(value) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept { return Mask(vdupq_n_u32(value ? 0xFFFFFFFFu : 0u)); }
    KEEL_SIMD_INLINE bool any() const noexcept { return vmaxvq_u32(m) != 0; }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return vminvq_u32(m) == 0xFFFFFFFFu; }
    KEEL_SIMD_INLINE int bits() const noexcept {
        alignas(16) uint32_t t[4];
        vst1q_u32(t, m);
        return (t[0] ? 1 : 0) | (t[1] ? 2 : 0) | (t[2] ? 4 : 0) | (t[3] ? 8 : 0);
    }
};

template <>
struct Vec<float, 4> {
    static constexpr int kLanes = 4;
    float32x4_t v;

    KEEL_SIMD_INLINE Vec() noexcept : v(vdupq_n_f32(0.0f)) {}
    KEEL_SIMD_INLINE explicit Vec(float32x4_t value) noexcept : v(value) {}

    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(vdupq_n_f32(0.0f)); }
    KEEL_SIMD_INLINE static Vec broadcast(float value) noexcept { return Vec(vdupq_n_f32(value)); }
    KEEL_SIMD_INLINE static Vec fromLanes(float a, float b, float c, float d) noexcept {
        alignas(16) const float t[4] = {a, b, c, d};
        return Vec(vld1q_f32(t));
    }
    KEEL_SIMD_INLINE static Vec load(const float* p) noexcept { return Vec(vld1q_f32(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const float* p) noexcept { return Vec(vld1q_f32(p)); }
    KEEL_SIMD_INLINE static Vec loadPartial(const float* p, int count) noexcept {
        alignas(16) float t[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (count > 4) {
            count = 4;
        }
        if (count > 0) {
            std::memcpy(t, p, sizeof(float) * static_cast<std::size_t>(count));
        }
        return Vec(vld1q_f32(t));
    }
    KEEL_SIMD_INLINE static Vec iota(float start, float step) noexcept {
        return fromLanes(start, start + step, start + 2.0f * step, start + 3.0f * step);
    }
    KEEL_SIMD_INLINE void store(float* p) const noexcept { vst1q_f32(p, v); }
    KEEL_SIMD_INLINE void storeAligned(float* p) const noexcept { vst1q_f32(p, v); }
    KEEL_SIMD_INLINE void storePartial(float* p, int count) const noexcept {
        alignas(16) float t[4];
        vst1q_f32(t, v);
        if (count > 4) {
            count = 4;
        }
        if (count > 0) {
            std::memcpy(p, t, sizeof(float) * static_cast<std::size_t>(count));
        }
    }
    KEEL_SIMD_INLINE float lane(int i) const noexcept {
        alignas(16) float t[4];
        vst1q_f32(t, v);
        return t[i & 3];
    }
};

KEEL_SIMD_INLINE Vec<float, 4> operator+(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(vaddq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator-(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(vsubq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator*(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(vmulq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator/(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(vdivq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator-(Vec<float, 4> a) noexcept { return Vec<float, 4>(vnegq_f32(a.v)); }
// a < b ? a : b and a > b ? a : b (vec.hpp's rule): vminq and vmaxq return NaN when either operand
// is one, where x86 and the rule return b, and the kernels' clamps rely on that.
KEEL_SIMD_INLINE Vec<float, 4> min(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(vbslq_f32(vcltq_f32(a.v, b.v), a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> max(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(vbslq_f32(vcgtq_f32(a.v, b.v), a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> abs(Vec<float, 4> a) noexcept { return Vec<float, 4>(vabsq_f32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> sqrt(Vec<float, 4> a) noexcept { return Vec<float, 4>(vsqrtq_f32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> fma(Vec<float, 4> a, Vec<float, 4> b, Vec<float, 4> c) noexcept {
    return Vec<float, 4>(vfmaq_f32(c.v, a.v, b.v));
}
KEEL_SIMD_INLINE Vec<float, 4> floor(Vec<float, 4> a) noexcept { return Vec<float, 4>(vrndmq_f32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> round(Vec<float, 4> a) noexcept { return Vec<float, 4>(vrndnq_f32(a.v)); }
KEEL_SIMD_INLINE Mask<float, 4> lessThan(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(vcltq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> lessEqual(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(vcleq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> greaterThan(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(vcgtq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> greaterEqual(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(vcgeq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> equal(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(vceqq_f32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> select(Mask<float, 4> m, Vec<float, 4> whenTrue, Vec<float, 4> whenFalse) noexcept {
    return Vec<float, 4>(vbslq_f32(m.m, whenTrue.v, whenFalse.v));
}
KEEL_SIMD_INLINE Mask<float, 4> operator&(Mask<float, 4> a, Mask<float, 4> b) noexcept { return Mask<float, 4>(vandq_u32(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<float, 4> operator|(Mask<float, 4> a, Mask<float, 4> b) noexcept { return Mask<float, 4>(vorrq_u32(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<float, 4> operator~(Mask<float, 4> a) noexcept { return Mask<float, 4>(vmvnq_u32(a.m)); }
/// ((l0 + l1) + (l2 + l3)), the x86 order. Until 2026-11-12 the code added the halves first, which is
/// (l0 + l2) + (l1 + l3), under this same comment.
KEEL_SIMD_INLINE float horizontalSum(Vec<float, 4> a) noexcept {
    const float32x2_t pair = vpadd_f32(vget_low_f32(a.v), vget_high_f32(a.v)); // l0+l1, l2+l3
    return vget_lane_f32(vpadd_f32(pair, pair), 0);
}
KEEL_SIMD_INLINE float horizontalMax(Vec<float, 4> a) noexcept { return vmaxvq_f32(a.v); }
KEEL_SIMD_INLINE void interleave2(Vec<float, 4> a, Vec<float, 4> b, Vec<float, 4>& lo, Vec<float, 4>& hi) noexcept {
    lo = Vec<float, 4>(vzip1q_f32(a.v, b.v));
    hi = Vec<float, 4>(vzip2q_f32(a.v, b.v));
}
KEEL_SIMD_INLINE void deinterleave2(Vec<float, 4> lo, Vec<float, 4> hi, Vec<float, 4>& a, Vec<float, 4>& b) noexcept {
    a = Vec<float, 4>(vuzp1q_f32(lo.v, hi.v));
    b = Vec<float, 4>(vuzp2q_f32(lo.v, hi.v));
}
KEEL_SIMD_INLINE Vec<float, 4> swapPairs(Vec<float, 4> a) noexcept { return Vec<float, 4>(vrev64q_f32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> reverseLanes(Vec<float, 4> a) noexcept {
    const float32x4_t pairs = vrev64q_f32(a.v); // a1 a0 a3 a2
    return Vec<float, 4>(vextq_f32(pairs, pairs, 2)); // a3 a2 a1 a0
}

template <>
struct Vec<int32_t, 4> {
    static constexpr int kLanes = 4;
    int32x4_t v;

    KEEL_SIMD_INLINE Vec() noexcept : v(vdupq_n_s32(0)) {}
    KEEL_SIMD_INLINE explicit Vec(int32x4_t value) noexcept : v(value) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(vdupq_n_s32(0)); }
    KEEL_SIMD_INLINE static Vec broadcast(int32_t value) noexcept { return Vec(vdupq_n_s32(value)); }
    KEEL_SIMD_INLINE static Vec load(const int32_t* p) noexcept { return Vec(vld1q_s32(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const int32_t* p) noexcept { return Vec(vld1q_s32(p)); }
    KEEL_SIMD_INLINE static Vec iota(int32_t start, int32_t step) noexcept {
        alignas(16) const int32_t t[4] = {start, start + step, start + 2 * step, start + 3 * step};
        return Vec(vld1q_s32(t));
    }
    KEEL_SIMD_INLINE void store(int32_t* p) const noexcept { vst1q_s32(p, v); }
    KEEL_SIMD_INLINE void storeAligned(int32_t* p) const noexcept { vst1q_s32(p, v); }
    KEEL_SIMD_INLINE int32_t lane(int i) const noexcept {
        alignas(16) int32_t t[4];
        vst1q_s32(t, v);
        return t[i & 3];
    }
};

KEEL_SIMD_INLINE Vec<int32_t, 4> operator+(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(vaddq_s32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator-(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(vsubq_s32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator*(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(vmulq_s32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator&(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(vandq_s32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator|(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(vorrq_s32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator^(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(veorq_s32(a.v, b.v)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 4> shiftLeft(Vec<int32_t, 4> a) noexcept { return Vec<int32_t, 4>(vshlq_n_s32(a.v, K)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 4> shiftRightArithmetic(Vec<int32_t, 4> a) noexcept { return Vec<int32_t, 4>(vshrq_n_s32(a.v, K)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> toIntTruncate(Vec<float, 4> a) noexcept { return Vec<int32_t, 4>(vcvtq_s32_f32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> toFloat(Vec<int32_t, 4> a) noexcept { return Vec<float, 4>(vcvtq_f32_s32(a.v)); }

// ---- 2 x double ----------------------------------------------------------------------------------

template <>
struct Mask<double, 2> {
    static constexpr int kLanes = 2;
    uint64x2_t m;

    KEEL_SIMD_INLINE Mask() noexcept : m(vdupq_n_u64(0)) {}
    KEEL_SIMD_INLINE explicit Mask(uint64x2_t value) noexcept : m(value) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept { return Mask(vdupq_n_u64(value ? ~std::uint64_t{0} : 0u)); }
    KEEL_SIMD_INLINE bool any() const noexcept { return vmaxvq_u32(vreinterpretq_u32_u64(m)) != 0; }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return vminvq_u32(vreinterpretq_u32_u64(m)) == 0xFFFFFFFFu; }
    KEEL_SIMD_INLINE int bits() const noexcept {
        return (vgetq_lane_u64(m, 0) != 0 ? 1 : 0) | (vgetq_lane_u64(m, 1) != 0 ? 2 : 0);
    }
};

template <>
struct Vec<double, 2> {
    static constexpr int kLanes = 2;
    float64x2_t v;

    KEEL_SIMD_INLINE Vec() noexcept : v(vdupq_n_f64(0.0)) {}
    KEEL_SIMD_INLINE explicit Vec(float64x2_t value) noexcept : v(value) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(vdupq_n_f64(0.0)); }
    KEEL_SIMD_INLINE static Vec broadcast(double value) noexcept { return Vec(vdupq_n_f64(value)); }
    KEEL_SIMD_INLINE static Vec fromLanes(double a, double b) noexcept {
        alignas(16) const double t[2] = {a, b};
        return Vec(vld1q_f64(t));
    }
    KEEL_SIMD_INLINE static Vec load(const double* p) noexcept { return Vec(vld1q_f64(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const double* p) noexcept { return Vec(vld1q_f64(p)); }
    KEEL_SIMD_INLINE void store(double* p) const noexcept { vst1q_f64(p, v); }
    KEEL_SIMD_INLINE void storeAligned(double* p) const noexcept { vst1q_f64(p, v); }
    KEEL_SIMD_INLINE double lane(int i) const noexcept {
        alignas(16) double t[2];
        vst1q_f64(t, v);
        return t[i & 1];
    }
};

KEEL_SIMD_INLINE Vec<double, 2> operator+(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(vaddq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator-(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(vsubq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator*(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(vmulq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator/(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(vdivq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator-(Vec<double, 2> a) noexcept { return Vec<double, 2>(vnegq_f64(a.v)); }
KEEL_SIMD_INLINE Vec<double, 2> min(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(vbslq_f64(vcltq_f64(a.v, b.v), a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> max(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(vbslq_f64(vcgtq_f64(a.v, b.v), a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> floor(Vec<double, 2> a) noexcept { return Vec<double, 2>(vrndmq_f64(a.v)); }
KEEL_SIMD_INLINE Mask<double, 2> lessThan(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(vcltq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> lessEqual(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(vcleq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> greaterThan(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(vcgtq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> greaterEqual(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(vcgeq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> equal(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(vceqq_f64(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> select(Mask<double, 2> m, Vec<double, 2> whenTrue, Vec<double, 2> whenFalse) noexcept {
    return Vec<double, 2>(vbslq_f64(m.m, whenTrue.v, whenFalse.v));
}
KEEL_SIMD_INLINE Mask<double, 2> operator&(Mask<double, 2> a, Mask<double, 2> b) noexcept { return Mask<double, 2>(vandq_u64(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<double, 2> operator|(Mask<double, 2> a, Mask<double, 2> b) noexcept { return Mask<double, 2>(vorrq_u64(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<double, 2> operator~(Mask<double, 2> a) noexcept { return Mask<double, 2>(veorq_u64(a.m, vdupq_n_u64(~std::uint64_t{0}))); }
/// The four int32 (truncated) or float lanes of two double pairs, the low pair first. Out of the
/// int32 range this keeps the low 32 bits, where x86 gives INT32_MIN: vec.hpp says not to depend on it.
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32Pair(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
    return Vec<int32_t, 4>(vcombine_s32(vmovn_s64(vcvtq_s64_f64(lo.v)), vmovn_s64(vcvtq_s64_f64(hi.v))));
}
/// toInt32Wrapped for two double pairs: the conversion to int64 is exact for a whole number, and the
/// narrowing keeps its low 32 bits.
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32WrappedPair(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
    return Vec<int32_t, 4>(vcombine_s32(vmovn_s64(vcvtq_s64_f64(lo.v)), vmovn_s64(vcvtq_s64_f64(hi.v))));
}
KEEL_SIMD_INLINE Vec<float, 4> toFloatPair(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
    return Vec<float, 4>(vcombine_f32(vcvt_f32_f64(lo.v), vcvt_f32_f64(hi.v)));
}
KEEL_SIMD_INLINE void toDoublePair(Vec<float, 4> a, Vec<double, 2>& lo, Vec<double, 2>& hi) noexcept {
    lo = Vec<double, 2>(vcvt_f64_f32(vget_low_f32(a.v)));
    hi = Vec<double, 2>(vcvt_high_f64_f32(a.v));
}

// ---- gathers, 4 lanes (lane loads) ----------------------------------------------------------------

KEEL_SIMD_INLINE Vec<float, 4> gather(const float* base, Vec<int32_t, 4> index) noexcept {
    alignas(16) int32_t i[4];
    index.storeAligned(i);
    return Vec<float, 4>::fromLanes(base[i[0]], base[i[1]], base[i[2]], base[i[3]]);
}
KEEL_SIMD_INLINE Vec<float, 4> gatherLanes(const float* const* bases, Vec<int32_t, 4> index) noexcept {
    alignas(16) int32_t i[4];
    index.storeAligned(i);
    return Vec<float, 4>::fromLanes(bases[0][i[0]], bases[1][i[1]], bases[2][i[2]], bases[3][i[3]]);
}

KEEL_SIMD_NAMESPACE_END
