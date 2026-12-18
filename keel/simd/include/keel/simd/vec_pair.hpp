#pragma once

// keel:fragment <keel/simd/vec.hpp>
// 8-lane vectors as a pair of 4-lane vectors (and 4-lane doubles as a pair of 2-lane ones) for
// targets without 256-bit registers (SSE4.1 baseline, NEON). On the avx2 target vec_x86.hpp
// provides the native specialisations instead. Included by vec.hpp only.

#include <keel/simd/target.hpp>

#include <cstdint>

#if !KEEL_SIMD_SCALAR && !(KEEL_SIMD_TARGET_AVX2 && KEEL_SIMD_X86)

KEEL_SIMD_NAMESPACE_BEGIN

template <>
struct Mask<float, 8> {
    static constexpr int kLanes = 8;
    Mask<float, 4> lo;
    Mask<float, 4> hi;

    Mask() noexcept = default;
    KEEL_SIMD_INLINE Mask(Mask<float, 4> l, Mask<float, 4> h) noexcept : lo(l), hi(h) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept { return Mask(Mask<float, 4>::all(value), Mask<float, 4>::all(value)); }
    KEEL_SIMD_INLINE bool any() const noexcept { return lo.any() || hi.any(); }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return lo.allTrue() && hi.allTrue(); }
    KEEL_SIMD_INLINE int bits() const noexcept { return lo.bits() | (hi.bits() << 4); }
};

template <>
struct Vec<float, 8> {
    static constexpr int kLanes = 8;
    Vec<float, 4> lo;
    Vec<float, 4> hi;

    Vec() noexcept = default;
    KEEL_SIMD_INLINE Vec(Vec<float, 4> l, Vec<float, 4> h) noexcept : lo(l), hi(h) {}

    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(Vec<float, 4>::zero(), Vec<float, 4>::zero()); }
    KEEL_SIMD_INLINE static Vec broadcast(float value) noexcept {
        return Vec(Vec<float, 4>::broadcast(value), Vec<float, 4>::broadcast(value));
    }
    KEEL_SIMD_INLINE static Vec load(const float* p) noexcept { return Vec(Vec<float, 4>::load(p), Vec<float, 4>::load(p + 4)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const float* p) noexcept {
        return Vec(Vec<float, 4>::loadAligned(p), Vec<float, 4>::loadAligned(p + 4));
    }
    KEEL_SIMD_INLINE static Vec loadPartial(const float* p, int count) noexcept {
        return Vec(Vec<float, 4>::loadPartial(p, count), Vec<float, 4>::loadPartial(p + 4, count - 4));
    }
    /// Lane k is start + k * step, as the native eight lanes compute it. Until 2026-11-12 the high
    /// half was (start + 4 * step) + (k - 4) * step, which rounds differently for a step that is not
    /// exact, so the two x86 targets disagreed in a last bit.
    KEEL_SIMD_INLINE static Vec iota(float start, float step) noexcept {
        return Vec(Vec<float, 4>::iota(start, step),
                   Vec<float, 4>::fromLanes(start + 4.0f * step, start + 5.0f * step, start + 6.0f * step, start + 7.0f * step));
    }
    KEEL_SIMD_INLINE void store(float* p) const noexcept {
        lo.store(p);
        hi.store(p + 4);
    }
    KEEL_SIMD_INLINE void storeAligned(float* p) const noexcept {
        lo.storeAligned(p);
        hi.storeAligned(p + 4);
    }
    KEEL_SIMD_INLINE void storePartial(float* p, int count) const noexcept {
        lo.storePartial(p, count);
        hi.storePartial(p + 4, count - 4);
    }
    KEEL_SIMD_INLINE float lane(int i) const noexcept { return (i & 7) < 4 ? lo.lane(i) : hi.lane(i - 4); }
    KEEL_SIMD_INLINE Vec<float, 4> low() const noexcept { return lo; }
    KEEL_SIMD_INLINE Vec<float, 4> high() const noexcept { return hi; }
    KEEL_SIMD_INLINE static Vec join(Vec<float, 4> l, Vec<float, 4> h) noexcept { return Vec(l, h); }
};

KEEL_SIMD_INLINE Vec<float, 8> operator+(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(a.lo + b.lo, a.hi + b.hi); }
KEEL_SIMD_INLINE Vec<float, 8> operator-(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(a.lo - b.lo, a.hi - b.hi); }
KEEL_SIMD_INLINE Vec<float, 8> operator*(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(a.lo * b.lo, a.hi * b.hi); }
KEEL_SIMD_INLINE Vec<float, 8> operator/(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(a.lo / b.lo, a.hi / b.hi); }
KEEL_SIMD_INLINE Vec<float, 8> operator-(Vec<float, 8> a) noexcept { return Vec<float, 8>(-a.lo, -a.hi); }
KEEL_SIMD_INLINE Vec<float, 8> min(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(min(a.lo, b.lo), min(a.hi, b.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> max(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Vec<float, 8>(max(a.lo, b.lo), max(a.hi, b.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> abs(Vec<float, 8> a) noexcept { return Vec<float, 8>(abs(a.lo), abs(a.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> sqrt(Vec<float, 8> a) noexcept { return Vec<float, 8>(sqrt(a.lo), sqrt(a.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> fma(Vec<float, 8> a, Vec<float, 8> b, Vec<float, 8> c) noexcept {
    return Vec<float, 8>(fma(a.lo, b.lo, c.lo), fma(a.hi, b.hi, c.hi));
}
KEEL_SIMD_INLINE Vec<float, 8> floor(Vec<float, 8> a) noexcept { return Vec<float, 8>(floor(a.lo), floor(a.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> round(Vec<float, 8> a) noexcept { return Vec<float, 8>(round(a.lo), round(a.hi)); }
KEEL_SIMD_INLINE Mask<float, 8> lessThan(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(lessThan(a.lo, b.lo), lessThan(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<float, 8> lessEqual(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(lessEqual(a.lo, b.lo), lessEqual(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<float, 8> greaterThan(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(greaterThan(a.lo, b.lo), greaterThan(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<float, 8> greaterEqual(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(greaterEqual(a.lo, b.lo), greaterEqual(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<float, 8> equal(Vec<float, 8> a, Vec<float, 8> b) noexcept { return Mask<float, 8>(equal(a.lo, b.lo), equal(a.hi, b.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> select(Mask<float, 8> m, Vec<float, 8> whenTrue, Vec<float, 8> whenFalse) noexcept {
    return Vec<float, 8>(select(m.lo, whenTrue.lo, whenFalse.lo), select(m.hi, whenTrue.hi, whenFalse.hi));
}
KEEL_SIMD_INLINE Mask<float, 8> operator&(Mask<float, 8> a, Mask<float, 8> b) noexcept { return Mask<float, 8>(a.lo & b.lo, a.hi & b.hi); }
KEEL_SIMD_INLINE Mask<float, 8> operator|(Mask<float, 8> a, Mask<float, 8> b) noexcept { return Mask<float, 8>(a.lo | b.lo, a.hi | b.hi); }
KEEL_SIMD_INLINE Mask<float, 8> operator~(Mask<float, 8> a) noexcept { return Mask<float, 8>(~a.lo, ~a.hi); }
/// The halves added lane by lane, then the 4-lane tree: ((l0 + l4) + (l1 + l5)) + ((l2 + l6) + (l3 + l7)),
/// the same order as the AVX2 target.
KEEL_SIMD_INLINE float horizontalSum(Vec<float, 8> a) noexcept { return horizontalSum(a.lo + a.hi); }
KEEL_SIMD_INLINE float horizontalMax(Vec<float, 8> a) noexcept { return horizontalMax(max(a.lo, a.hi)); }
KEEL_SIMD_INLINE void interleave2(Vec<float, 8> a, Vec<float, 8> b, Vec<float, 8>& lo, Vec<float, 8>& hi) noexcept {
    interleave2(a.lo, b.lo, lo.lo, lo.hi);
    interleave2(a.hi, b.hi, hi.lo, hi.hi);
}
KEEL_SIMD_INLINE void deinterleave2(Vec<float, 8> lo, Vec<float, 8> hi, Vec<float, 8>& a, Vec<float, 8>& b) noexcept {
    deinterleave2(lo.lo, lo.hi, a.lo, b.lo);
    deinterleave2(hi.lo, hi.hi, a.hi, b.hi);
}
KEEL_SIMD_INLINE Vec<float, 8> swapPairs(Vec<float, 8> a) noexcept {
    Vec<float, 8> r;
    r.lo = swapPairs(a.lo);
    r.hi = swapPairs(a.hi);
    return r;
}
KEEL_SIMD_INLINE Vec<float, 8> reverseLanes(Vec<float, 8> a) noexcept {
    Vec<float, 8> r;
    r.lo = reverseLanes(a.hi);
    r.hi = reverseLanes(a.lo);
    return r;
}

template <>
struct Vec<int32_t, 8> {
    static constexpr int kLanes = 8;
    Vec<int32_t, 4> lo;
    Vec<int32_t, 4> hi;

    Vec() noexcept = default;
    KEEL_SIMD_INLINE Vec(Vec<int32_t, 4> l, Vec<int32_t, 4> h) noexcept : lo(l), hi(h) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(Vec<int32_t, 4>::zero(), Vec<int32_t, 4>::zero()); }
    KEEL_SIMD_INLINE static Vec broadcast(int32_t value) noexcept {
        return Vec(Vec<int32_t, 4>::broadcast(value), Vec<int32_t, 4>::broadcast(value));
    }
    KEEL_SIMD_INLINE static Vec load(const int32_t* p) noexcept { return Vec(Vec<int32_t, 4>::load(p), Vec<int32_t, 4>::load(p + 4)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const int32_t* p) noexcept {
        return Vec(Vec<int32_t, 4>::loadAligned(p), Vec<int32_t, 4>::loadAligned(p + 4));
    }
    KEEL_SIMD_INLINE static Vec iota(int32_t start, int32_t step) noexcept {
        return Vec(Vec<int32_t, 4>::iota(start, step), Vec<int32_t, 4>::iota(start + 4 * step, step));
    }
    KEEL_SIMD_INLINE void store(int32_t* p) const noexcept {
        lo.store(p);
        hi.store(p + 4);
    }
    KEEL_SIMD_INLINE void storeAligned(int32_t* p) const noexcept {
        lo.storeAligned(p);
        hi.storeAligned(p + 4);
    }
    KEEL_SIMD_INLINE int32_t lane(int i) const noexcept { return (i & 7) < 4 ? lo.lane(i) : hi.lane(i - 4); }
    KEEL_SIMD_INLINE Vec<int32_t, 4> low() const noexcept { return lo; }
    KEEL_SIMD_INLINE Vec<int32_t, 4> high() const noexcept { return hi; }
    KEEL_SIMD_INLINE static Vec join(Vec<int32_t, 4> l, Vec<int32_t, 4> h) noexcept { return Vec(l, h); }
};

KEEL_SIMD_INLINE Vec<int32_t, 8> operator+(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(a.lo + b.lo, a.hi + b.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator-(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(a.lo - b.lo, a.hi - b.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator*(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(a.lo * b.lo, a.hi * b.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator&(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(a.lo & b.lo, a.hi & b.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator|(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(a.lo | b.lo, a.hi | b.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 8> operator^(Vec<int32_t, 8> a, Vec<int32_t, 8> b) noexcept { return Vec<int32_t, 8>(a.lo ^ b.lo, a.hi ^ b.hi); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 8> shiftLeft(Vec<int32_t, 8> a) noexcept { return Vec<int32_t, 8>(shiftLeft<K>(a.lo), shiftLeft<K>(a.hi)); }
template <int K>
KEEL_SIMD_INLINE Vec<int32_t, 8> shiftRightArithmetic(Vec<int32_t, 8> a) noexcept {
    return Vec<int32_t, 8>(shiftRightArithmetic<K>(a.lo), shiftRightArithmetic<K>(a.hi));
}
KEEL_SIMD_INLINE Vec<int32_t, 8> toIntTruncate(Vec<float, 8> a) noexcept { return Vec<int32_t, 8>(toIntTruncate(a.lo), toIntTruncate(a.hi)); }
KEEL_SIMD_INLINE Vec<float, 8> toFloat(Vec<int32_t, 8> a) noexcept { return Vec<float, 8>(toFloat(a.lo), toFloat(a.hi)); }

// ---- 4 x double as a pair of 2-lane vectors ----------------------------------------------------

template <>
struct Mask<double, 4> {
    static constexpr int kLanes = 4;
    Mask<double, 2> lo;
    Mask<double, 2> hi;

    Mask() noexcept = default;
    KEEL_SIMD_INLINE Mask(Mask<double, 2> l, Mask<double, 2> h) noexcept : lo(l), hi(h) {}
    KEEL_SIMD_INLINE static Mask all(bool value) noexcept { return Mask(Mask<double, 2>::all(value), Mask<double, 2>::all(value)); }
    KEEL_SIMD_INLINE bool any() const noexcept { return lo.any() || hi.any(); }
    KEEL_SIMD_INLINE bool allTrue() const noexcept { return lo.allTrue() && hi.allTrue(); }
    KEEL_SIMD_INLINE int bits() const noexcept { return lo.bits() | (hi.bits() << 2); }
};

template <>
struct Vec<double, 4> {
    static constexpr int kLanes = 4;
    Vec<double, 2> lo;
    Vec<double, 2> hi;

    Vec() noexcept = default;
    KEEL_SIMD_INLINE Vec(Vec<double, 2> l, Vec<double, 2> h) noexcept : lo(l), hi(h) {}
    KEEL_SIMD_INLINE static Vec zero() noexcept { return Vec(Vec<double, 2>::zero(), Vec<double, 2>::zero()); }
    KEEL_SIMD_INLINE static Vec broadcast(double value) noexcept {
        return Vec(Vec<double, 2>::broadcast(value), Vec<double, 2>::broadcast(value));
    }
    KEEL_SIMD_INLINE static Vec fromLanes(double a, double b, double c, double d) noexcept {
        return Vec(Vec<double, 2>::fromLanes(a, b), Vec<double, 2>::fromLanes(c, d));
    }
    KEEL_SIMD_INLINE static Vec load(const double* p) noexcept { return Vec(Vec<double, 2>::load(p), Vec<double, 2>::load(p + 2)); }
    KEEL_SIMD_INLINE static Vec loadAligned(const double* p) noexcept {
        return Vec(Vec<double, 2>::loadAligned(p), Vec<double, 2>::loadAligned(p + 2));
    }
    KEEL_SIMD_INLINE void store(double* p) const noexcept {
        lo.store(p);
        hi.store(p + 2);
    }
    KEEL_SIMD_INLINE void storeAligned(double* p) const noexcept {
        lo.storeAligned(p);
        hi.storeAligned(p + 2);
    }
    KEEL_SIMD_INLINE double lane(int i) const noexcept { return (i & 3) < 2 ? lo.lane(i) : hi.lane(i - 2); }
    KEEL_SIMD_INLINE Vec<double, 2> low() const noexcept { return lo; }
    KEEL_SIMD_INLINE Vec<double, 2> high() const noexcept { return hi; }
    KEEL_SIMD_INLINE static Vec join(Vec<double, 2> l, Vec<double, 2> h) noexcept { return Vec(l, h); }
};

KEEL_SIMD_INLINE Vec<double, 4> operator+(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(a.lo + b.lo, a.hi + b.hi); }
KEEL_SIMD_INLINE Vec<double, 4> operator-(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(a.lo - b.lo, a.hi - b.hi); }
KEEL_SIMD_INLINE Vec<double, 4> operator*(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(a.lo * b.lo, a.hi * b.hi); }
KEEL_SIMD_INLINE Vec<double, 4> operator/(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(a.lo / b.lo, a.hi / b.hi); }
KEEL_SIMD_INLINE Vec<double, 4> operator-(Vec<double, 4> a) noexcept { return Vec<double, 4>(-a.lo, -a.hi); }
KEEL_SIMD_INLINE Vec<double, 4> min(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(min(a.lo, b.lo), min(a.hi, b.hi)); }
KEEL_SIMD_INLINE Vec<double, 4> max(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Vec<double, 4>(max(a.lo, b.lo), max(a.hi, b.hi)); }
KEEL_SIMD_INLINE Vec<double, 4> floor(Vec<double, 4> a) noexcept { return Vec<double, 4>(floor(a.lo), floor(a.hi)); }
KEEL_SIMD_INLINE Mask<double, 4> lessThan(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(lessThan(a.lo, b.lo), lessThan(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<double, 4> lessEqual(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(lessEqual(a.lo, b.lo), lessEqual(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<double, 4> greaterThan(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(greaterThan(a.lo, b.lo), greaterThan(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<double, 4> greaterEqual(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(greaterEqual(a.lo, b.lo), greaterEqual(a.hi, b.hi)); }
KEEL_SIMD_INLINE Mask<double, 4> equal(Vec<double, 4> a, Vec<double, 4> b) noexcept { return Mask<double, 4>(equal(a.lo, b.lo), equal(a.hi, b.hi)); }
KEEL_SIMD_INLINE Vec<double, 4> select(Mask<double, 4> m, Vec<double, 4> whenTrue, Vec<double, 4> whenFalse) noexcept {
    return Vec<double, 4>(select(m.lo, whenTrue.lo, whenFalse.lo), select(m.hi, whenTrue.hi, whenFalse.hi));
}
KEEL_SIMD_INLINE Mask<double, 4> operator&(Mask<double, 4> a, Mask<double, 4> b) noexcept { return Mask<double, 4>(a.lo & b.lo, a.hi & b.hi); }
KEEL_SIMD_INLINE Mask<double, 4> operator|(Mask<double, 4> a, Mask<double, 4> b) noexcept { return Mask<double, 4>(a.lo | b.lo, a.hi | b.hi); }
KEEL_SIMD_INLINE Mask<double, 4> operator~(Mask<double, 4> a) noexcept { return Mask<double, 4>(~a.lo, ~a.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32(Vec<double, 4> a) noexcept { return toInt32Pair(a.lo, a.hi); }
KEEL_SIMD_INLINE Vec<int32_t, 4> toInt32Wrapped(Vec<double, 4> a) noexcept { return toInt32WrappedPair(a.lo, a.hi); }
KEEL_SIMD_INLINE Vec<float, 4> toFloat(Vec<double, 4> a) noexcept { return toFloatPair(a.lo, a.hi); }
KEEL_SIMD_INLINE Vec<double, 4> toDouble(Vec<float, 4> a) noexcept {
    Vec<double, 4> r;
    toDoublePair(a, r.lo, r.hi);
    return r;
}

// ---- gathers, 8 lanes, as two 4-lane gathers ------------------------------------------------------

KEEL_SIMD_INLINE Vec<float, 8> gather(const float* base, Vec<int32_t, 8> index) noexcept {
    return Vec<float, 8>(gather(base, index.lo), gather(base, index.hi));
}
KEEL_SIMD_INLINE Vec<float, 8> gatherLanes(const float* const* bases, Vec<int32_t, 8> index) noexcept {
    return Vec<float, 8>(gatherLanes(bases, index.lo), gatherLanes(bases + 4, index.hi));
}

KEEL_SIMD_NAMESPACE_END

#endif
