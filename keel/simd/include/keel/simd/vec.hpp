#pragma once

#include <keel/simd/target.hpp>

#include <cmath>
#include <cstdint>
#include <cstring>

// Typed SIMD vectors (docs/adr/0004). vec_x86.hpp and vec_neon.hpp specialise Vec<float, 4>,
// Vec<float, 8>, Vec<int32_t, 4> and Vec<int32_t, 8> with intrinsics. The primary templates below
// are the fallback for an architecture with neither: no build or test here instantiates them for the
// types the kernels use, and at the edges - a NaN, a signed zero, a value outside an integer's range,
// the order of a horizontal sum - they are not what the intrinsics do (the review's second pass,
// 2026-11-12, lists where). An operation's contract is the sentence on it; where that sentence
// names a rule (min, max, toInt32Wrapped) every implementation follows the rule. Operations are free
// functions so that the same code compiles against any implementation:
//
//   using V = simd::Vec<float, simd::kNativeLanes>;
//   for (uint32_t i = 0; i + V::kLanes <= n; i += V::kLanes) (V::load(a + i) * gain).store(out + i);
//
// Lane order is memory order. Horizontal sums use a fixed per-target order; results between
// targets agree within documented tolerances, not bit-exactly (REALTIME_SAFETY.md RS-12).
//
// Doubles: Vec<double, 2> (x86 SSE2, NEON) and Vec<double, 4> (native on AVX2, a pair elsewhere)
// carry positions that need more than 24 bits of integer part (grain read positions); they
// convert to int32 and float lanes and back. Gathers read a table per lane index: gather()
// from one base, gatherLanes() from one base per lane (a window table per grain).

KEEL_SIMD_NAMESPACE_BEGIN

/// Number of float lanes processed per native vector on this target.
inline constexpr int kNativeLanes = KEEL_SIMD_TARGET_AVX2 ? 8 : 4;

template <class T, int N>
struct Vec {
    static constexpr int kLanes = N;
    T d[static_cast<std::size_t>(N)];

    KEEL_FORCE_INLINE static Vec zero() noexcept { return broadcast(T{}); }
    KEEL_FORCE_INLINE static Vec broadcast(T value) noexcept {
        Vec r;
        for (int i = 0; i < N; ++i) {
            r.d[i] = value;
        }
        return r;
    }
    KEEL_FORCE_INLINE static Vec load(const T* p) noexcept {
        Vec r;
        std::memcpy(r.d, p, sizeof(r.d));
        return r;
    }
    KEEL_FORCE_INLINE static Vec loadAligned(const T* p) noexcept { return load(p); }
    KEEL_FORCE_INLINE static Vec loadPartial(const T* p, int count) noexcept {
        Vec r = zero();
        if (count > N) {
            count = N;
        }
        if (count > 0) {
            std::memcpy(r.d, p, sizeof(T) * static_cast<std::size_t>(count));
        }
        return r;
    }
    KEEL_FORCE_INLINE static Vec iota(T start, T step) noexcept {
        Vec r;
        for (int i = 0; i < N; ++i) {
            r.d[i] = static_cast<T>(start + step * static_cast<T>(i));
        }
        return r;
    }
    KEEL_FORCE_INLINE void store(T* p) const noexcept { std::memcpy(p, d, sizeof(d)); }
    KEEL_FORCE_INLINE void storeAligned(T* p) const noexcept { store(p); }
    KEEL_FORCE_INLINE void storePartial(T* p, int count) const noexcept {
        if (count > N) {
            count = N;
        }
        if (count > 0) {
            std::memcpy(p, d, sizeof(T) * static_cast<std::size_t>(count));
        }
    }
    KEEL_FORCE_INLINE T lane(int i) const noexcept { return d[i & (N - 1)]; }
};

template <class T, int N>
struct Mask {
    static constexpr int kLanes = N;
    bool b[static_cast<std::size_t>(N)];

    KEEL_FORCE_INLINE static Mask all(bool value) noexcept {
        Mask r;
        for (int i = 0; i < N; ++i) {
            r.b[i] = value;
        }
        return r;
    }
    KEEL_FORCE_INLINE bool any() const noexcept {
        for (int i = 0; i < N; ++i) {
            if (b[i]) {
                return true;
            }
        }
        return false;
    }
    KEEL_FORCE_INLINE bool allTrue() const noexcept {
        for (int i = 0; i < N; ++i) {
            if (!b[i]) {
                return false;
            }
        }
        return true;
    }
    KEEL_FORCE_INLINE int bits() const noexcept {
        int r = 0;
        for (int i = 0; i < N; ++i) {
            r |= (b[i] ? 1 : 0) << i;
        }
        return r;
    }
};

// ---- generic (scalar) operations -------------------------------------------------------------------

#define KEEL_SIMD_SCALAR_BINARY(name, expr)                                                                  \
    template <class T, int N>                                                                                \
    KEEL_FORCE_INLINE Vec<T, N> name(const Vec<T, N>& a, const Vec<T, N>& b) noexcept {                      \
        Vec<T, N> r;                                                                                         \
        for (int i = 0; i < N; ++i) {                                                                        \
            r.d[i] = static_cast<T>(expr);                                                                   \
        }                                                                                                    \
        return r;                                                                                            \
    }

KEEL_SIMD_SCALAR_BINARY(operator+, a.d[i] + b.d[i])
KEEL_SIMD_SCALAR_BINARY(operator-, a.d[i] - b.d[i])
KEEL_SIMD_SCALAR_BINARY(operator*, a.d[i] * b.d[i])
KEEL_SIMD_SCALAR_BINARY(operator/, a.d[i] / b.d[i])
// min(a, b) is a < b ? a : b and max(a, b) is a > b ? a : b, on every target: a NaN in a gives b.
// Kernels clamp with max(x, low) and then min(that, high), and rely on a NaN x leaving as a bound.
KEEL_SIMD_SCALAR_BINARY(min, a.d[i] < b.d[i] ? a.d[i] : b.d[i])
KEEL_SIMD_SCALAR_BINARY(max, a.d[i] > b.d[i] ? a.d[i] : b.d[i])
KEEL_SIMD_SCALAR_BINARY(operator&, a.d[i] & b.d[i])
KEEL_SIMD_SCALAR_BINARY(operator|, a.d[i] | b.d[i])
KEEL_SIMD_SCALAR_BINARY(operator^, a.d[i] ^ b.d[i])
#undef KEEL_SIMD_SCALAR_BINARY

template <class T, int N>
KEEL_FORCE_INLINE Vec<T, N> operator-(const Vec<T, N>& a) noexcept {
    Vec<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<T>(-a.d[i]);
    }
    return r;
}

template <class T, int N>
KEEL_FORCE_INLINE Vec<T, N> abs(const Vec<T, N>& a) noexcept {
    Vec<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = a.d[i] < T{} ? static_cast<T>(-a.d[i]) : a.d[i];
    }
    return r;
}

template <int N>
KEEL_FORCE_INLINE Vec<float, N> sqrt(const Vec<float, N>& a) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = std::sqrt(a.d[i]);
    }
    return r;
}

/// a * b + c (fused where the hardware supports it; the scalar fallback rounds twice).
template <int N>
KEEL_FORCE_INLINE Vec<float, N> fma(const Vec<float, N>& a, const Vec<float, N>& b, const Vec<float, N>& c) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = a.d[i] * b.d[i] + c.d[i];
    }
    return r;
}

template <int N>
KEEL_FORCE_INLINE Vec<float, N> floor(const Vec<float, N>& a) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        const float truncated = static_cast<float>(static_cast<long long>(a.d[i]));
        r.d[i] = truncated > a.d[i] ? truncated - 1.0f : truncated;
    }
    return r;
}

/// Round half to even.
template <int N>
KEEL_FORCE_INLINE Vec<float, N> round(const Vec<float, N>& a) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = std::nearbyint(a.d[i]);
    }
    return r;
}

#define KEEL_SIMD_SCALAR_COMPARE(name, op)                                                                   \
    template <class T, int N>                                                                                \
    KEEL_FORCE_INLINE Mask<T, N> name(const Vec<T, N>& a, const Vec<T, N>& b) noexcept {                     \
        Mask<T, N> r;                                                                                        \
        for (int i = 0; i < N; ++i) {                                                                        \
            r.b[i] = a.d[i] op b.d[i];                                                                       \
        }                                                                                                    \
        return r;                                                                                            \
    }

KEEL_SIMD_SCALAR_COMPARE(lessThan, <)
KEEL_SIMD_SCALAR_COMPARE(lessEqual, <=)
KEEL_SIMD_SCALAR_COMPARE(greaterThan, >)
KEEL_SIMD_SCALAR_COMPARE(greaterEqual, >=)
KEEL_SIMD_SCALAR_COMPARE(equal, ==)
#undef KEEL_SIMD_SCALAR_COMPARE

template <class T, int N>
KEEL_FORCE_INLINE Vec<T, N> select(const Mask<T, N>& m, const Vec<T, N>& whenTrue, const Vec<T, N>& whenFalse) noexcept {
    Vec<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = m.b[i] ? whenTrue.d[i] : whenFalse.d[i];
    }
    return r;
}

template <class T, int N>
KEEL_FORCE_INLINE Mask<T, N> operator&(const Mask<T, N>& a, const Mask<T, N>& b) noexcept {
    Mask<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.b[i] = a.b[i] && b.b[i];
    }
    return r;
}

template <class T, int N>
KEEL_FORCE_INLINE Mask<T, N> operator|(const Mask<T, N>& a, const Mask<T, N>& b) noexcept {
    Mask<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.b[i] = a.b[i] || b.b[i];
    }
    return r;
}

template <class T, int N>
KEEL_FORCE_INLINE Mask<T, N> operator~(const Mask<T, N>& a) noexcept {
    Mask<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.b[i] = !a.b[i];
    }
    return r;
}

/// Sum of all lanes in ascending lane order (scalar fallback); intrinsics use a fixed tree.
template <class T, int N>
KEEL_FORCE_INLINE T horizontalSum(const Vec<T, N>& a) noexcept {
    T sum = a.d[0];
    for (int i = 1; i < N; ++i) {
        sum = static_cast<T>(sum + a.d[i]);
    }
    return sum;
}

template <class T, int N>
KEEL_FORCE_INLINE T horizontalMax(const Vec<T, N>& a) noexcept {
    T m = a.d[0];
    for (int i = 1; i < N; ++i) {
        m = a.d[i] > m ? a.d[i] : m;
    }
    return m;
}

/// lo = a0 b0 a1 b1 ..., hi = a(N/2) b(N/2) ... (stereo interleave of two channel vectors).
template <class T, int N>
KEEL_FORCE_INLINE void interleave2(const Vec<T, N>& a, const Vec<T, N>& b, Vec<T, N>& lo, Vec<T, N>& hi) noexcept {
    for (int i = 0; i < N / 2; ++i) {
        lo.d[2 * i] = a.d[i];
        lo.d[2 * i + 1] = b.d[i];
        hi.d[2 * i] = a.d[N / 2 + i];
        hi.d[2 * i + 1] = b.d[N / 2 + i];
    }
}

/// Inverse of interleave2.
template <class T, int N>
KEEL_FORCE_INLINE void deinterleave2(const Vec<T, N>& lo, const Vec<T, N>& hi, Vec<T, N>& a, Vec<T, N>& b) noexcept {
    for (int i = 0; i < N / 2; ++i) {
        a.d[i] = lo.d[2 * i];
        b.d[i] = lo.d[2 * i + 1];
        a.d[N / 2 + i] = hi.d[2 * i];
        b.d[N / 2 + i] = hi.d[2 * i + 1];
    }
}

/// Swaps the lanes of every adjacent pair: a0 a1 a2 a3 -> a1 a0 a3 a2 (the real/imaginary swap
/// of interleaved complex numbers).
template <class T, int N>
KEEL_FORCE_INLINE Vec<T, N> swapPairs(const Vec<T, N>& a) noexcept {
    Vec<T, N> r;
    for (int i = 0; i < N; i += 2) {
        r.d[i] = a.d[i + 1];
        r.d[i + 1] = a.d[i];
    }
    return r;
}

/// Reverses the lane order: a0 a1 ... a(N-1) -> a(N-1) ... a1 a0.
template <class T, int N>
KEEL_FORCE_INLINE Vec<T, N> reverseLanes(const Vec<T, N>& a) noexcept {
    Vec<T, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = a.d[N - 1 - i];
    }
    return r;
}

template <int N>
KEEL_FORCE_INLINE Vec<int32_t, N> toIntTruncate(const Vec<float, N>& a) noexcept {
    Vec<int32_t, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<int32_t>(a.d[i]);
    }
    return r;
}

template <int N>
KEEL_FORCE_INLINE Vec<float, N> toFloat(const Vec<int32_t, N>& a) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<float>(a.d[i]);
    }
    return r;
}

template <int K, int N>
KEEL_FORCE_INLINE Vec<int32_t, N> shiftLeft(const Vec<int32_t, N>& a) noexcept {
    Vec<int32_t, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<int32_t>(static_cast<uint32_t>(a.d[i]) << K);
    }
    return r;
}

template <int K, int N>
KEEL_FORCE_INLINE Vec<int32_t, N> shiftRightArithmetic(const Vec<int32_t, N>& a) noexcept {
    Vec<int32_t, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = a.d[i] >> K;
    }
    return r;
}

// ---- doubles and gathers (generic) ----------------------------------------------------------------

template <int N>
KEEL_FORCE_INLINE Vec<double, N> floor(const Vec<double, N>& a) noexcept {
    Vec<double, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = std::floor(a.d[i]);
    }
    return r;
}

/// Truncates toward zero. A lane outside the int32 range (NaN included) becomes INT32_MIN on x86,
/// which is what its conversion returns; another target may give something else, so no kernel may
/// depend on it. An index that can leave the range goes through toInt32Wrapped.
template <int N>
KEEL_FORCE_INLINE Vec<int32_t, N> toInt32(const Vec<double, N>& a) noexcept {
    Vec<int32_t, N> r;
    for (int i = 0; i < N; ++i) {
        const double x = a.d[i];
        r.d[i] = (x >= -2147483648.0 && x < 2147483648.0) ? static_cast<int32_t>(x) : INT32_MIN;
    }
    return r;
}

/// A whole number modulo 2^32, as an int32: what an index into a power-of-two ring needs, since the
/// ring's mask keeps the low bits whatever the high ones were. Exact for every whole number of
/// magnitude below 2^51, on every target; a fraction, a NaN or a larger magnitude gives an
/// unspecified lane. toInt32 saturates instead, which sent every read of a live ring to its first
/// frames once 2^31 frames had been written (12 h 26 min at 48 kHz; found on 2026-11-12).
template <int N>
KEEL_FORCE_INLINE Vec<int32_t, N> toInt32Wrapped(const Vec<double, N>& a) noexcept {
    Vec<int32_t, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<int32_t>(static_cast<uint32_t>(static_cast<int64_t>(a.d[i])));
    }
    return r;
}

template <int N>
KEEL_FORCE_INLINE Vec<float, N> toFloat(const Vec<double, N>& a) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<float>(a.d[i]);
    }
    return r;
}

template <int N>
KEEL_FORCE_INLINE Vec<double, N> toDouble(const Vec<float, N>& a) noexcept {
    Vec<double, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = static_cast<double>(a.d[i]);
    }
    return r;
}

/// base[index] per lane.
template <int N>
KEEL_FORCE_INLINE Vec<float, N> gather(const float* base, const Vec<int32_t, N>& index) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = base[index.d[i]];
    }
    return r;
}

/// bases[lane][index] per lane: one table per lane.
template <int N>
KEEL_FORCE_INLINE Vec<float, N> gatherLanes(const float* const* bases, const Vec<int32_t, N>& index) noexcept {
    Vec<float, N> r;
    for (int i = 0; i < N; ++i) {
        r.d[i] = bases[i][index.d[i]];
    }
    return r;
}

KEEL_SIMD_NAMESPACE_END

#if KEEL_SIMD_X86
#include <keel/simd/vec_x86.hpp>
#elif KEEL_SIMD_NEON
#include <keel/simd/vec_neon.hpp>
#endif
#include <keel/simd/vec_pair.hpp>

KEEL_SIMD_NAMESPACE_BEGIN

/// Called at the end of a kernel; on AVX targets clears the upper register halves so that the
/// baseline code that follows does not pay SSE/AVX transition penalties.
KEEL_SIMD_INLINE void finishKernel() noexcept {
#if KEEL_SIMD_TARGET_AVX2 && KEEL_SIMD_X86
    _mm256_zeroupper();
#endif
}

KEEL_SIMD_NAMESPACE_END
