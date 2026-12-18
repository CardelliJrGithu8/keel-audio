#pragma once

// keel:fragment <keel/simd/vec.hpp>
// x86-64 implementations: Vec<float, 4> / Vec<int32_t, 4> / Vec<double, 2> on SSE4.1 (the
// x86-64-v2 baseline) and Vec<float, 8> / Vec<int32_t, 8> / Vec<double, 4> on AVX2+FMA when this
// unit is compiled for the avx2 target; gathers are hardware gathers there and lane loads on the
// baseline. Included by vec.hpp only.

#include <keel/simd/target.hpp>

#include <immintrin.h>

#include <cstdint>
#include <cstring>

KEEL_SIMD_NAMESPACE_BEGIN

// ================================================================================================
// 4 x float (SSE4.1; FMA when the unit targets avx2)
// ================================================================================================

template <>
struct Mask<float, 4> {
    static constexpr int kLanes = 4;
    __m128 m;

    KEEL_SIMD_INLINE Mask() noexcept : m(_mm_setzero_ps()) {}
    KEEL_SIMD_INLINE explicit Mask(__m128 value) noexcept : m(value) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept {
        return Mask(value ? _mm_castsi128_ps(_mm_set1_epi32(-1)) : _mm_setzero_ps());
    }
    KEEL_SIMD_INLINE bool any() const noexcept { return _mm_movemask_ps(m) != 0; }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return _mm_movemask_ps(m) == 0xF; }
    KEEL_SIMD_INLINE int bits() const noexcept { return _mm_movemask_ps(m); }
};

template <>
struct Vec<float, 4> {
    static constexpr int kLanes = 4;
    __m128 v;

    KEEL_SIMD_INLINE Vec() noexcept : v(_mm_setzero_ps()) {}
    KEEL_SIMD_INLINE explicit Vec(__m128 value) noexcept : v(value) {}

    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(_mm_setzero_ps()); }
    KEEL_SIMD_INLINE static Vec broadcast(float value) noexcept { return Vec(_mm_set1_ps(value)); }
    KEEL_SIMD_INLINE static Vec fromLanes(float a, float b, float c, float d) noexcept {
        return Vec(_mm_setr_ps(a, b, c, d));
    }
    KEEL_SIMD_INLINE static Vec load(const float* p) noexcept { return Vec(_mm_loadu_ps(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const float* p) noexcept { return Vec(_mm_load_ps(p)); }
    KEEL_SIMD_INLINE static Vec loadPartial(const float* p, int count) noexcept {
        alignas(16) float t[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        if (count > 4) {
            count = 4;
        }
        if (count > 0) {
            std::memcpy(t, p, sizeof(float) * static_cast<std::size_t>(count));
        }
        return Vec(_mm_load_ps(t));
    }
    KEEL_SIMD_INLINE static Vec iota(float start, float step) noexcept {
        return Vec(_mm_setr_ps(start, start + step, start + 2.0f * step, start + 3.0f * step));
    }
    KEEL_SIMD_INLINE void store(float* p) const noexcept { _mm_storeu_ps(p, v); }
    KEEL_SIMD_INLINE void storeAligned(float* p) const noexcept { _mm_store_ps(p, v); }
    KEEL_SIMD_INLINE void storePartial(float* p, int count) const noexcept {
        alignas(16) float t[4];
        _mm_store_ps(t, v);
        if (count > 4) {
            count = 4;
        }
        if (count > 0) {
            std::memcpy(p, t, sizeof(float) * static_cast<std::size_t>(count));
        }
    }
    KEEL_SIMD_INLINE float lane(int i) const noexcept {
        alignas(16) float t[4];
        _mm_store_ps(t, v);
        return t[i & 3];
    }
};

KEEL_SIMD_INLINE Vec<float, 4> operator+(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(_mm_add_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator-(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(_mm_sub_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator*(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(_mm_mul_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator/(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(_mm_div_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> operator-(Vec<float, 4> a) noexcept {
    return Vec<float, 4>(_mm_xor_ps(a.v, _mm_set1_ps(-0.0f)));
}
KEEL_SIMD_INLINE Vec<float, 4> min(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(_mm_min_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> max(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Vec<float, 4>(_mm_max_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> abs(Vec<float, 4> a) noexcept {
    return Vec<float, 4>(_mm_andnot_ps(_mm_set1_ps(-0.0f), a.v));
}
KEEL_SIMD_INLINE Vec<float, 4> sqrt(Vec<float, 4> a) noexcept { return Vec<float, 4>(_mm_sqrt_ps(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> fma(Vec<float, 4> a, Vec<float, 4> b, Vec<float, 4> c) noexcept {
#if KEEL_SIMD_TARGET_AVX2
    return Vec<float, 4>(_mm_fmadd_ps(a.v, b.v, c.v));
#else
    return Vec<float, 4>(_mm_add_ps(_mm_mul_ps(a.v, b.v), c.v));
#endif
}
KEEL_SIMD_INLINE Vec<float, 4> floor(Vec<float, 4> a) noexcept { return Vec<float, 4>(_mm_floor_ps(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> round(Vec<float, 4> a) noexcept {
    return Vec<float, 4>(_mm_round_ps(a.v, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
}
KEEL_SIMD_INLINE Mask<float, 4> lessThan(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(_mm_cmplt_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> lessEqual(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(_mm_cmple_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> greaterThan(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(_mm_cmpgt_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> greaterEqual(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(_mm_cmpge_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<float, 4> equal(Vec<float, 4> a, Vec<float, 4> b) noexcept { return Mask<float, 4>(_mm_cmpeq_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 4> select(Mask<float, 4> m, Vec<float, 4> whenTrue, Vec<float, 4> whenFalse) noexcept {
    return Vec<float, 4>(_mm_blendv_ps(whenFalse.v, whenTrue.v, m.m));
}
KEEL_SIMD_INLINE Mask<float, 4> operator&(Mask<float, 4> a, Mask<float, 4> b) noexcept { return Mask<float, 4>(_mm_and_ps(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<float, 4> operator|(Mask<float, 4> a, Mask<float, 4> b) noexcept { return Mask<float, 4>(_mm_or_ps(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<float, 4> operator~(Mask<float, 4> a) noexcept {
    return Mask<float, 4>(_mm_xor_ps(a.m, _mm_castsi128_ps(_mm_set1_epi32(-1))));
}
/// ((l0 + l1) + (l2 + l3))
KEEL_SIMD_INLINE float horizontalSum(Vec<float, 4> a) noexcept {
    const __m128 shuf = _mm_movehdup_ps(a.v);          // l1 l1 l3 l3
    const __m128 sums = _mm_add_ps(a.v, shuf);         // l0+l1, -, l2+l3, -
    const __m128 high = _mm_movehl_ps(sums, sums);     // l2+l3 ...
    return _mm_cvtss_f32(_mm_add_ss(sums, high));
}
KEEL_SIMD_INLINE float horizontalMax(Vec<float, 4> a) noexcept {
    const __m128 m1 = _mm_max_ps(a.v, _mm_movehl_ps(a.v, a.v));
    const __m128 m2 = _mm_max_ss(m1, _mm_movehdup_ps(m1));
    return _mm_cvtss_f32(m2);
}
KEEL_SIMD_INLINE void interleave2(Vec<float, 4> a, Vec<float, 4> b, Vec<float, 4>& lo, Vec<float, 4>& hi) noexcept {
    lo = Vec<float, 4>(_mm_unpacklo_ps(a.v, b.v));
    hi = Vec<float, 4>(_mm_unpackhi_ps(a.v, b.v));
}
KEEL_SIMD_INLINE void deinterleave2(Vec<float, 4> lo, Vec<float, 4> hi, Vec<float, 4>& a, Vec<float, 4>& b) noexcept {
    a = Vec<float, 4>(_mm_shuffle_ps(lo.v, hi.v, _MM_SHUFFLE(2, 0, 2, 0)));
    b = Vec<float, 4>(_mm_shuffle_ps(lo.v, hi.v, _MM_SHUFFLE(3, 1, 3, 1)));
}
KEEL_SIMD_INLINE Vec<float, 4> swapPairs(Vec<float, 4> a) noexcept {
    return Vec<float, 4>(_mm_shuffle_ps(a.v, a.v, _MM_SHUFFLE(2, 3, 0, 1)));
}
KEEL_SIMD_INLINE Vec<float, 4> reverseLanes(Vec<float, 4> a) noexcept {
    return Vec<float, 4>(_mm_shuffle_ps(a.v, a.v, _MM_SHUFFLE(0, 1, 2, 3)));
}

// ---- 4 x int32 ---------------------------------------------------------------------------------

template <>
struct Vec<int32_t, 4> {
    static constexpr int kLanes = 4;
    __m128i v;

    KEEL_SIMD_INLINE Vec() noexcept : v(_mm_setzero_si128()) {}
    KEEL_SIMD_INLINE explicit Vec(__m128i value) noexcept : v(value) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(_mm_setzero_si128()); }
    KEEL_SIMD_INLINE static Vec broadcast(int32_t value) noexcept { return Vec(_mm_set1_epi32(value)); }
    KEEL_SIMD_INLINE static Vec load(const int32_t* p) noexcept {
        return Vec(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p)));
    }
    KEEL_SIMD_INLINE static Vec loadAligned(const int32_t* p) noexcept {
        return Vec(_mm_load_si128(reinterpret_cast<const __m128i*>(p)));
    }
    KEEL_SIMD_INLINE static Vec iota(int32_t start, int32_t step) noexcept {
        return Vec(_mm_setr_epi32(start, start + step, start + 2 * step, start + 3 * step));
    }
    KEEL_SIMD_INLINE void store(int32_t* p) const noexcept { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
    KEEL_SIMD_INLINE void storeAligned(int32_t* p) const noexcept { _mm_store_si128(reinterpret_cast<__m128i*>(p), v); }
    KEEL_SIMD_INLINE int32_t lane(int i) const noexcept {
        alignas(16) int32_t t[4];
        _mm_store_si128(reinterpret_cast<__m128i*>(t), v);
        return t[i & 3];
    }
};

KEEL_SIMD_INLINE Vec<int32_t, 4> operator+(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(_mm_add_epi32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator-(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(_mm_sub_epi32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator*(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(_mm_mullo_epi32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator&(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(_mm_and_si128(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator|(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(_mm_or_si128(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> operator^(Vec<int32_t, 4> a, Vec<int32_t, 4> b) noexcept { return Vec<int32_t, 4>(_mm_xor_si128(a.v, b.v)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 4> shiftLeft(Vec<int32_t, 4> a) noexcept { return Vec<int32_t, 4>(_mm_slli_epi32(a.v, K)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 4> shiftRightArithmetic(Vec<int32_t, 4> a) noexcept { return Vec<int32_t, 4>(_mm_srai_epi32(a.v, K)); }
KEEL_SIMD_INLINE Vec<int32_t, 4> toIntTruncate(Vec<float, 4> a) noexcept { return Vec<int32_t, 4>(_mm_cvttps_epi32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 4> toFloat(Vec<int32_t, 4> a) noexcept { return Vec<float, 4>(_mm_cvtepi32_ps(a.v)); }

// ---- 2 x double (SSE2 / SSE4.1) ------------------------------------------------------------------

template <>
struct Mask<double, 2> {
    static constexpr int kLanes = 2;
    __m128d m;

    KEEL_SIMD_INLINE Mask() noexcept : m(_mm_setzero_pd()) {}
    KEEL_SIMD_INLINE explicit Mask(__m128d value) noexcept : m(value) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept {
        return Mask(value ? _mm_castsi128_pd(_mm_set1_epi32(-1)) : _mm_setzero_pd());
    }
    KEEL_SIMD_INLINE bool any() const noexcept { return _mm_movemask_pd(m) != 0; }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return _mm_movemask_pd(m) == 0x3; }
    KEEL_SIMD_INLINE int bits() const noexcept { return _mm_movemask_pd(m); }
};

template <>
struct Vec<double, 2> {
    static constexpr int kLanes = 2;
    __m128d v;

    KEEL_SIMD_INLINE Vec() noexcept : v(_mm_setzero_pd()) {}
    KEEL_SIMD_INLINE explicit Vec(__m128d value) noexcept : v(value) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(_mm_setzero_pd()); }
    KEEL_SIMD_INLINE static Vec broadcast(double value) noexcept { return Vec(_mm_set1_pd(value)); }
    KEEL_SIMD_INLINE static Vec fromLanes(double a, double b) noexcept { return Vec(_mm_setr_pd(a, b)); }
    KEEL_SIMD_INLINE static Vec load(const double* p) noexcept { return Vec(_mm_loadu_pd(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const double* p) noexcept { return Vec(_mm_load_pd(p)); }
    KEEL_SIMD_INLINE void store(double* p) const noexcept { _mm_storeu_pd(p, v); }
    KEEL_SIMD_INLINE void storeAligned(double* p) const noexcept { _mm_store_pd(p, v); }
    KEEL_SIMD_INLINE double lane(int i) const noexcept {
        alignas(16) double t[2];
        _mm_store_pd(t, v);
        return t[i & 1];
    }
};

KEEL_SIMD_INLINE Vec<double, 2> operator+(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(_mm_add_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator-(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(_mm_sub_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator*(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(_mm_mul_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator/(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(_mm_div_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> operator-(Vec<double, 2> a) noexcept { return Vec<double, 2>(_mm_xor_pd(a.v, _mm_set1_pd(-0.0))); }
KEEL_SIMD_INLINE Vec<double, 2> min(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(_mm_min_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> max(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Vec<double, 2>(_mm_max_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> floor(Vec<double, 2> a) noexcept { return Vec<double, 2>(_mm_floor_pd(a.v)); }
KEEL_SIMD_INLINE Mask<double, 2> lessThan(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(_mm_cmplt_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> lessEqual(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(_mm_cmple_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> greaterThan(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(_mm_cmpgt_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> greaterEqual(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(_mm_cmpge_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Mask<double, 2> equal(Vec<double, 2> a, Vec<double, 2> b) noexcept { return Mask<double, 2>(_mm_cmpeq_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 2> select(Mask<double, 2> m, Vec<double, 2> whenTrue, Vec<double, 2> whenFalse) noexcept {
    return Vec<double, 2>(_mm_blendv_pd(whenFalse.v, whenTrue.v, m.m));
}
KEEL_SIMD_INLINE Mask<double, 2> operator&(Mask<double, 2> a, Mask<double, 2> b) noexcept { return Mask<double, 2>(_mm_and_pd(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<double, 2> operator|(Mask<double, 2> a, Mask<double, 2> b) noexcept { return Mask<double, 2>(_mm_or_pd(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<double, 2> operator~(Mask<double, 2> a) noexcept {
    return Mask<double, 2>(_mm_xor_pd(a.m, _mm_castsi128_pd(_mm_set1_epi32(-1))));
}
/// The four int32 (truncated) or float lanes of two double pairs, the low pair first.
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32Pair(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
    return Vec<int32_t, 4>(_mm_unpacklo_epi64(_mm_cvttpd_epi32(lo.v), _mm_cvttpd_epi32(hi.v)));
}
/// toInt32Wrapped for two double pairs. Adding 1.5 * 2^52 to a whole number below 2^51 in magnitude
/// is exact and lands in [2^52, 2^53), where a double's mantissa field is the integer itself less
/// 2^52: the number plus 2^51. Its low 32 bits are the number modulo 2^32, and they are the low half
/// of each double, which the shuffle picks.
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32WrappedPair(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
    const __m128d bias = _mm_set1_pd(6755399441055744.0);
    const __m128 low = _mm_castpd_ps(_mm_add_pd(lo.v, bias));
    const __m128 high = _mm_castpd_ps(_mm_add_pd(hi.v, bias));
    return Vec<int32_t, 4>(_mm_castps_si128(_mm_shuffle_ps(low, high, _MM_SHUFFLE(2, 0, 2, 0))));
}
KEEL_SIMD_INLINE Vec<float, 4> toFloatPair(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
    return Vec<float, 4>(_mm_movelh_ps(_mm_cvtpd_ps(lo.v), _mm_cvtpd_ps(hi.v)));
}
KEEL_SIMD_INLINE void toDoublePair(Vec<float, 4> a, Vec<double, 2>& lo, Vec<double, 2>& hi) noexcept {
    lo = Vec<double, 2>(_mm_cvtps_pd(a.v));
    hi = Vec<double, 2>(_mm_cvtps_pd(_mm_movehl_ps(a.v, a.v)));
}

// ---- gathers, 4 lanes (hardware on the avx2 target, lane loads on the baseline) ----------------------

KEEL_SIMD_INLINE Vec<float, 4> gather(const float* base, Vec<int32_t, 4> index) noexcept {
#if KEEL_SIMD_TARGET_AVX2
    return Vec<float, 4>(_mm_i32gather_ps(base, index.v, 4));
#else
    alignas(16) int32_t i[4];
    index.storeAligned(i);
    return Vec<float, 4>(_mm_setr_ps(base[i[0]], base[i[1]], base[i[2]], base[i[3]]));
#endif
}
KEEL_SIMD_INLINE Vec<float, 4> gatherLanes(const float* const* bases, Vec<int32_t, 4> index) noexcept {
#if KEEL_SIMD_TARGET_AVX2
    // Absolute addresses: base + 4 * index per lane, gathered against a null base with scale 1.
    const __m256i addresses = _mm256_add_epi64(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(bases)),
                                               _mm256_slli_epi64(_mm256_cvtepi32_epi64(index.v), 2));
    return Vec<float, 4>(_mm256_i64gather_ps(static_cast<const float*>(nullptr), addresses, 1));
#else
    alignas(16) int32_t i[4];
    index.storeAligned(i);
    return Vec<float, 4>(_mm_setr_ps(bases[0][i[0]], bases[1][i[1]], bases[2][i[2]], bases[3][i[3]]));
#endif
}

#if KEEL_SIMD_TARGET_AVX2

// ================================================================================================
// 8 x float (AVX2 + FMA)
// ================================================================================================

template <>
struct Mask<float, 8> {
    static constexpr int kLanes = 8;
    __m256 m;

    KEEL_SIMD_INLINE Mask() noexcept : m(_mm256_setzero_ps()) {}
    KEEL_SIMD_INLINE explicit Mask(__m256 value) noexcept : m(value) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept {
        return Mask(value ? _mm256_castsi256_ps(_mm256_set1_epi32(-1)) : _mm256_setzero_ps());
    }
    KEEL_SIMD_INLINE bool any() const noexcept { return _mm256_movemask_ps(m) != 0; }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return _mm256_movemask_ps(m) == 0xFF; }
    KEEL_SIMD_INLINE int bits() const noexcept { return _mm256_movemask_ps(m); }
};

template <>
struct Vec<float, 8> {
    static constexpr int kLanes = 8;
    __m256 v;

    KEEL_SIMD_INLINE Vec() noexcept : v(_mm256_setzero_ps()) {}
    KEEL_SIMD_INLINE explicit Vec(__m256 value) noexcept : v(value) {}

    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(_mm256_setzero_ps()); }
    KEEL_SIMD_INLINE static Vec broadcast(float value) noexcept { return Vec(_mm256_set1_ps(value)); }
    KEEL_SIMD_INLINE static Vec load(const float* p) noexcept { return Vec(_mm256_loadu_ps(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const float* p) noexcept { return Vec(_mm256_load_ps(p)); }
    KEEL_SIMD_INLINE static Vec loadPartial(const float* p, int count) noexcept {
        alignas(32) float t[8] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
        if (count > 8) {
            count = 8;
        }
        if (count > 0) {
            std::memcpy(t, p, sizeof(float) * static_cast<std::size_t>(count));
        }
        return Vec(_mm256_load_ps(t));
    }
    KEEL_SIMD_INLINE static Vec iota(float start, float step) noexcept {
        return Vec(_mm256_setr_ps(start, start + step, start + 2.0f * step, start + 3.0f * step, start + 4.0f * step,
                                  start + 5.0f * step, start + 6.0f * step, start + 7.0f * step));
    }
    KEEL_SIMD_INLINE void store(float* p) const noexcept { _mm256_storeu_ps(p, v); }
    KEEL_SIMD_INLINE void storeAligned(float* p) const noexcept { _mm256_store_ps(p, v); }
    KEEL_SIMD_INLINE void storePartial(float* p, int count) const noexcept {
        alignas(32) float t[8];
        _mm256_store_ps(t, v);
        if (count > 8) {
            count = 8;
        }
        if (count > 0) {
            std::memcpy(p, t, sizeof(float) * static_cast<std::size_t>(count));
        }
    }
    KEEL_SIMD_INLINE float lane(int i) const noexcept {
        alignas(32) float t[8];
        _mm256_store_ps(t, v);
        return t[i & 7];
    }
    KEEL_SIMD_INLINE Vec<float, 4> low() const noexcept { return Vec<float, 4>(_mm256_castps256_ps128(v)); }
    KEEL_SIMD_INLINE Vec<float, 4> high() const noexcept { return Vec<float, 4>(_mm256_extractf128_ps(v, 1)); }
    KEEL_SIMD_INLINE static Vec join(Vec<float, 4> lo, Vec<float, 4> hi) noexcept {
        return Vec(_mm256_insertf128_ps(_mm256_castps128_ps256(lo.v), hi.v, 1));
    }
};

KEEL_SIMD_INLINE Vec<float, 8> operator+(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(_mm256_add_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 8> operator-(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(_mm256_sub_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 8> operator*(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(_mm256_mul_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 8> operator/(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(_mm256_div_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 8> operator-(Vec<float, 8> a) noexcept {
    return Vec<float, 8>(_mm256_xor_ps(a.v, _mm256_set1_ps(-0.0f)));
}
KEEL_SIMD_INLINE Vec<float, 8> min(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(_mm256_min_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 8> max(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(_mm256_max_ps(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<float, 8> abs(Vec<float, 8> a) noexcept {
    return Vec<float, 8>(_mm256_andnot_ps(_mm256_set1_ps(-0.0f), a.v));
}
KEEL_SIMD_INLINE Vec<float, 8> sqrt(Vec<float, 8> a) noexcept { return Vec<float, 8>(_mm256_sqrt_ps(a.v)); }
KEEL_SIMD_INLINE Vec<float, 8> fma(Vec<float, 8> a, Vec<float, 8> b, Vec<float, 8> c) noexcept {
    return Vec<float, 8>(_mm256_fmadd_ps(a.v, b.v, c.v));
}
KEEL_SIMD_INLINE Vec<float, 8> floor(Vec<float, 8> a) noexcept { return Vec<float, 8>(_mm256_floor_ps(a.v)); }
KEEL_SIMD_INLINE Vec<float, 8> round(Vec<float, 8> a) noexcept {
    return Vec<float, 8>(_mm256_round_ps(a.v, _MM_FROUND_TO_NEAREST_INT | _MM_FROUND_NO_EXC));
}
KEEL_SIMD_INLINE Mask<float, 8> lessThan(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(_mm256_cmp_ps(a.v, b.v, _CMP_LT_OQ)); }
KEEL_SIMD_INLINE Mask<float, 8> lessEqual(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(_mm256_cmp_ps(a.v, b.v, _CMP_LE_OQ)); }
KEEL_SIMD_INLINE Mask<float, 8> greaterThan(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(_mm256_cmp_ps(a.v, b.v, _CMP_GT_OQ)); }
KEEL_SIMD_INLINE Mask<float, 8> greaterEqual(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(_mm256_cmp_ps(a.v, b.v, _CMP_GE_OQ)); }
KEEL_SIMD_INLINE Mask<float, 8> equal(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(_mm256_cmp_ps(a.v, b.v, _CMP_EQ_OQ)); }
KEEL_SIMD_INLINE Vec<float, 8> select(Mask<float, 8> m, Vec<float, 8> whenTrue, Vec<float, 8> whenFalse) noexcept {
    return Vec<float, 8>(_mm256_blendv_ps(whenFalse.v, whenTrue.v, m.m));
}
KEEL_SIMD_INLINE Mask<float, 8> operator&(Mask<float, 8> a, Mask<float, 8> b) noexcept { return Mask<float, 8>(_mm256_and_ps(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<float, 8> operator|(Mask<float, 8> a, Mask<float, 8> b) noexcept { return Mask<float, 8>(_mm256_or_ps(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<float, 8> operator~(Mask<float, 8> a) noexcept {
    return Mask<float, 8>(_mm256_xor_ps(a.m, _mm256_castsi256_ps(_mm256_set1_epi32(-1))));
}
/// The halves added lane by lane, then the 4-lane tree: ((l0 + l4) + (l1 + l5)) + ((l2 + l6) + (l3 + l7)).
KEEL_SIMD_INLINE float horizontalSum(Vec<float, 8> a) noexcept { return horizontalSum(a.low() + a.high()); }
KEEL_SIMD_INLINE float horizontalMax(Vec<float, 8> a) noexcept { return horizontalMax(max(a.low(), a.high())); }
KEEL_SIMD_INLINE void interleave2(Vec<float, 8> a, Vec<float, 8> b, Vec<float, 8>& lo, Vec<float, 8>& hi) noexcept {
    const __m256 unpackLo = _mm256_unpacklo_ps(a.v, b.v); // a0 b0 a1 b1 | a4 b4 a5 b5
    const __m256 unpackHi = _mm256_unpackhi_ps(a.v, b.v); // a2 b2 a3 b3 | a6 b6 a7 b7
    lo = Vec<float, 8>(_mm256_permute2f128_ps(unpackLo, unpackHi, 0x20));
    hi = Vec<float, 8>(_mm256_permute2f128_ps(unpackLo, unpackHi, 0x31));
}
KEEL_SIMD_INLINE void deinterleave2(Vec<float, 8> lo, Vec<float, 8> hi, Vec<float, 8>& a, Vec<float, 8>& b) noexcept {
    const __m256 x = _mm256_permute2f128_ps(lo.v, hi.v, 0x20); // a0 b0 a1 b1 | a4 b4 a5 b5
    const __m256 y = _mm256_permute2f128_ps(lo.v, hi.v, 0x31); // a2 b2 a3 b3 | a6 b6 a7 b7
    a = Vec<float, 8>(_mm256_shuffle_ps(x, y, _MM_SHUFFLE(2, 0, 2, 0)));
    b = Vec<float, 8>(_mm256_shuffle_ps(x, y, _MM_SHUFFLE(3, 1, 3, 1)));
}
KEEL_SIMD_INLINE Vec<float, 8> swapPairs(Vec<float, 8> a) noexcept {
    return Vec<float, 8>(_mm256_permute_ps(a.v, _MM_SHUFFLE(2, 3, 0, 1)));
}
KEEL_SIMD_INLINE Vec<float, 8> reverseLanes(Vec<float, 8> a) noexcept {
    const __m256 halves = _mm256_permute2f128_ps(a.v, a.v, 0x01); // a4..a7 | a0..a3
    return Vec<float, 8>(_mm256_permute_ps(halves, _MM_SHUFFLE(0, 1, 2, 3)));
}

// ---- 8 x int32 ---------------------------------------------------------------------------------

template <>
struct Vec<int32_t, 8> {
    static constexpr int kLanes = 8;
    __m256i v;

    KEEL_SIMD_INLINE Vec() noexcept : v(_mm256_setzero_si256()) {}
    KEEL_SIMD_INLINE explicit Vec(__m256i value) noexcept : v(value) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(_mm256_setzero_si256()); }
    KEEL_SIMD_INLINE static Vec broadcast(int32_t value) noexcept { return Vec(_mm256_set1_epi32(value)); }
    KEEL_SIMD_INLINE static Vec load(const int32_t* p) noexcept {
        return Vec(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(p)));
    }
    KEEL_SIMD_INLINE static Vec loadAligned(const int32_t* p) noexcept {
        return Vec(_mm256_load_si256(reinterpret_cast<const __m256i*>(p)));
    }
    KEEL_SIMD_INLINE static Vec iota(int32_t start, int32_t step) noexcept {
        return Vec(_mm256_setr_epi32(start, start + step, start + 2 * step, start + 3 * step, start + 4 * step,
                                     start + 5 * step, start + 6 * step, start + 7 * step));
    }
    KEEL_SIMD_INLINE void store(int32_t* p) const noexcept { _mm256_storeu_si256(reinterpret_cast<__m256i*>(p), v); }
    KEEL_SIMD_INLINE void storeAligned(int32_t* p) const noexcept {
        _mm256_store_si256(reinterpret_cast<__m256i*>(p), v);
    }
    KEEL_SIMD_INLINE int32_t lane(int i) const noexcept {
        alignas(32) int32_t t[8];
        _mm256_store_si256(reinterpret_cast<__m256i*>(t), v);
        return t[i & 7];
    }
    KEEL_SIMD_INLINE Vec<int32_t, 4> low() const noexcept { return Vec<int32_t, 4>(_mm256_castsi256_si128(v)); }
    KEEL_SIMD_INLINE Vec<int32_t, 4> high() const noexcept { return Vec<int32_t, 4>(_mm256_extracti128_si256(v, 1)); }
    KEEL_SIMD_INLINE static Vec join(Vec<int32_t, 4> lo, Vec<int32_t, 4> hi) noexcept {
        return Vec(_mm256_inserti128_si256(_mm256_castsi128_si256(lo.v), hi.v, 1));
    }
};

KEEL_SIMD_INLINE Vec<int32_t, 8> operator+(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(_mm256_add_epi32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator-(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(_mm256_sub_epi32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator*(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(_mm256_mullo_epi32(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator&(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(_mm256_and_si256(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator|(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(_mm256_or_si256(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator^(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(_mm256_xor_si256(a.v, b.v)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 8> shiftLeft(Vec<int32_t, 8> a) noexcept { return Vec<int32_t, 8>(_mm256_slli_epi32(a.v, K)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 8> shiftRightArithmetic(Vec<int32_t, 8> a) noexcept { return Vec<int32_t, 8>(_mm256_srai_epi32(a.v, K)); }
KEEL_SIMD_INLINE Vec<int32_t, 8> toIntTruncate(Vec<float, 8> a) noexcept { return Vec<int32_t, 8>(_mm256_cvttps_epi32(a.v)); }
KEEL_SIMD_INLINE Vec<float, 8> toFloat(Vec<int32_t, 8> a) noexcept { return Vec<float, 8>(_mm256_cvtepi32_ps(a.v)); }

// ---- 4 x double (AVX) --------------------------------------------------------------------------

template <>
struct Mask<double, 4> {
    static constexpr int kLanes = 4;
    __m256d m;

    KEEL_SIMD_INLINE Mask() noexcept : m(_mm256_setzero_pd()) {}
    KEEL_SIMD_INLINE explicit Mask(__m256d value) noexcept : m(value) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept {
        return Mask(value ? _mm256_castsi256_pd(_mm256_set1_epi32(-1)) : _mm256_setzero_pd());
    }
    KEEL_SIMD_INLINE bool any() const noexcept { return _mm256_movemask_pd(m) != 0; }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return _mm256_movemask_pd(m) == 0xF; }
    KEEL_SIMD_INLINE int bits() const noexcept { return _mm256_movemask_pd(m); }
};

template <>
struct Vec<double, 4> {
    static constexpr int kLanes = 4;
    __m256d v;

    KEEL_SIMD_INLINE Vec() noexcept : v(_mm256_setzero_pd()) {}
    KEEL_SIMD_INLINE explicit Vec(__m256d value) noexcept : v(value) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(_mm256_setzero_pd()); }
    KEEL_SIMD_INLINE static Vec broadcast(double value) noexcept { return Vec(_mm256_set1_pd(value)); }
    KEEL_SIMD_INLINE static Vec fromLanes(double a, double b, double c, double d) noexcept { return Vec(_mm256_setr_pd(a, b, c, d)); }
    KEEL_SIMD_INLINE static Vec load(const double* p) noexcept { return Vec(_mm256_loadu_pd(p)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const double* p) noexcept { return Vec(_mm256_load_pd(p)); }
    KEEL_SIMD_INLINE void store(double* p) const noexcept { _mm256_storeu_pd(p, v); }
    KEEL_SIMD_INLINE void storeAligned(double* p) const noexcept { _mm256_store_pd(p, v); }
    KEEL_SIMD_INLINE double lane(int i) const noexcept {
        alignas(32) double t[4];
        _mm256_store_pd(t, v);
        return t[i & 3];
    }
    KEEL_SIMD_INLINE Vec<double, 2> low() const noexcept { return Vec<double, 2>(_mm256_castpd256_pd128(v)); }
    KEEL_SIMD_INLINE Vec<double, 2> high() const noexcept { return Vec<double, 2>(_mm256_extractf128_pd(v, 1)); }
    KEEL_SIMD_INLINE static Vec join(Vec<double, 2> lo, Vec<double, 2> hi) noexcept {
        return Vec(_mm256_insertf128_pd(_mm256_castpd128_pd256(lo.v), hi.v, 1));
    }
};

KEEL_SIMD_INLINE Vec<double, 4> operator+(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(_mm256_add_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 4> operator-(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(_mm256_sub_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 4> operator*(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(_mm256_mul_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 4> operator/(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(_mm256_div_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 4> operator-(Vec<double, 4> a) noexcept { return Vec<double, 4>(_mm256_xor_pd(a.v, _mm256_set1_pd(-0.0))); }
KEEL_SIMD_INLINE Vec<double, 4> min(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(_mm256_min_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 4> max(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(_mm256_max_pd(a.v, b.v)); }
KEEL_SIMD_INLINE Vec<double, 4> floor(Vec<double, 4> a) noexcept { return Vec<double, 4>(_mm256_floor_pd(a.v)); }
KEEL_SIMD_INLINE Mask<double, 4> lessThan(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(_mm256_cmp_pd(a.v, b.v, _CMP_LT_OQ)); }
KEEL_SIMD_INLINE Mask<double, 4> lessEqual(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(_mm256_cmp_pd(a.v, b.v, _CMP_LE_OQ)); }
KEEL_SIMD_INLINE Mask<double, 4> greaterThan(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(_mm256_cmp_pd(a.v, b.v, _CMP_GT_OQ)); }
KEEL_SIMD_INLINE Mask<double, 4> greaterEqual(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(_mm256_cmp_pd(a.v, b.v, _CMP_GE_OQ)); }
KEEL_SIMD_INLINE Mask<double, 4> equal(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(_mm256_cmp_pd(a.v, b.v, _CMP_EQ_OQ)); }
KEEL_SIMD_INLINE Vec<double, 4> select(Mask<double, 4> m, Vec<double, 4> whenTrue, Vec<double, 4> whenFalse) noexcept {
    return Vec<double, 4>(_mm256_blendv_pd(whenFalse.v, whenTrue.v, m.m));
}
KEEL_SIMD_INLINE Mask<double, 4> operator&(Mask<double, 4> a, Mask<double, 4> b) noexcept { return Mask<double, 4>(_mm256_and_pd(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<double, 4> operator|(Mask<double, 4> a, Mask<double, 4> b) noexcept { return Mask<double, 4>(_mm256_or_pd(a.m, b.m)); }
KEEL_SIMD_INLINE Mask<double, 4> operator~(Mask<double, 4> a) noexcept {
    return Mask<double, 4>(_mm256_xor_pd(a.m, _mm256_castsi256_pd(_mm256_set1_epi32(-1))));
}
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32(Vec<double, 4> a) noexcept { return Vec<int32_t, 4>(_mm256_cvttpd_epi32(a.v)); }
/// As toInt32WrappedPair, on four doubles: the low half of each, gathered into the low four lanes.
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32Wrapped(Vec<double, 4> a) noexcept {
    const __m256i bits = _mm256_castpd_si256(_mm256_add_pd(a.v, _mm256_set1_pd(6755399441055744.0)));
    return Vec<int32_t, 4>(_mm256_castsi256_si128(_mm256_permutevar8x32_epi32(bits, _mm256_setr_epi32(0, 2, 4, 6, 0, 0, 0, 0))));
}
KEEL_SIMD_INLINE Vec<float, 4> toFloat(Vec<double, 4> a) noexcept { return Vec<float, 4>(_mm256_cvtpd_ps(a.v)); }
KEEL_SIMD_INLINE Vec<double, 4> toDouble(Vec<float, 4> a) noexcept { return Vec<double, 4>(_mm256_cvtps_pd(a.v)); }

// ---- gathers, 8 lanes (AVX2) ---------------------------------------------------------------------

KEEL_SIMD_INLINE Vec<float, 8> gather(const float* base, Vec<int32_t, 8> index) noexcept {
    return Vec<float, 8>(_mm256_i32gather_ps(base, index.v, 4));
}
KEEL_SIMD_INLINE Vec<float, 8> gatherLanes(const float* const* bases, Vec<int32_t, 8> index) noexcept {
    const __m256i addressesLo = _mm256_add_epi64(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(bases)),
                                                 _mm256_slli_epi64(_mm256_cvtepi32_epi64(_mm256_castsi256_si128(index.v)), 2));
    const __m256i addressesHi = _mm256_add_epi64(_mm256_loadu_si256(reinterpret_cast<const __m256i*>(bases + 4)),
                                                 _mm256_slli_epi64(_mm256_cvtepi32_epi64(_mm256_extracti128_si256(index.v, 1)), 2));
    const __m128 lo = _mm256_i64gather_ps(static_cast<const float*>(nullptr), addressesLo, 1);
    const __m128 hi = _mm256_i64gather_ps(static_cast<const float*>(nullptr), addressesHi, 1);
    return Vec<float, 8>(_mm256_insertf128_ps(_mm256_castps128_ps256(lo), hi, 1));
}

#endif // KEEL_SIMD_TARGET_AVX2

KEEL_SIMD_NAMESPACE_END
