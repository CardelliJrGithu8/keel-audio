#pragma once

#include <keel/base/platform.hpp>

// Instruction-set target selection for multi-target compilation (docs/adr/0004).
//
// A translation unit compiled by keel_add_simd_kernels receives KEEL_SIMD_TARGET_NAME (baseline,
// avx2, ...) and KEEL_SIMD_TARGET_<NAME>=1. Every other unit is a baseline unit. The simd headers
// place all vector types inside `keel::simd::<target>` (an inline namespace), so that identical
// source produces distinct symbols per target and dispatch can select among them at runtime.
//
// KEEL_SIMD_ATTR is the per-function target attribute on Clang/GCC; MSVC needs none because its
// intrinsics are available without architecture flags. Every function that touches wide vector
// types carries it, so that scalar code in the same unit keeps the baseline encoding.

#if !defined(KEEL_SIMD_TARGET_NAME)
#define KEEL_SIMD_TARGET_NAME baseline
#endif

#if defined(KEEL_SIMD_BASELINE_AVX2) && !defined(KEEL_SIMD_TARGET_AVX2)
#define KEEL_SIMD_TARGET_AVX2 1
#endif
#if !defined(KEEL_SIMD_TARGET_AVX2)
#define KEEL_SIMD_TARGET_AVX2 0
#endif

#define KEEL_SIMD_NAMESPACE_BEGIN                                                                            \
    namespace keel::simd {                                                                                   \
    inline namespace KEEL_SIMD_TARGET_NAME {
#define KEEL_SIMD_NAMESPACE_END                                                                              \
    }                                                                                                        \
    }

#define KEEL_SIMD_CONCAT_IMPL(a, b) a##b
#define KEEL_SIMD_CONCAT(a, b) KEEL_SIMD_CONCAT_IMPL(a, b)
/// Appends the target name to an identifier (for per-target test and kernel names).
#define KEEL_SIMD_TARGET_SUFFIX(identifier) KEEL_SIMD_CONCAT(KEEL_SIMD_CONCAT(identifier, _), KEEL_SIMD_TARGET_NAME)

#if defined(KEEL_SIMD_FORCE_SCALAR)
#define KEEL_SIMD_SCALAR 1
#define KEEL_SIMD_X86 0
#define KEEL_SIMD_NEON 0
#elif KEEL_ARCH_X64
#define KEEL_SIMD_SCALAR 0
#define KEEL_SIMD_X86 1
#define KEEL_SIMD_NEON 0
#elif KEEL_ARCH_ARM64
#define KEEL_SIMD_SCALAR 0
#define KEEL_SIMD_X86 0
#define KEEL_SIMD_NEON 1
#else
#define KEEL_SIMD_SCALAR 1
#define KEEL_SIMD_X86 0
#define KEEL_SIMD_NEON 0
#endif

#if KEEL_SIMD_TARGET_AVX2 && KEEL_SIMD_X86 && (KEEL_COMPILER_CLANG || KEEL_COMPILER_GCC) && !defined(KEEL_SIMD_BASELINE_AVX2)
#define KEEL_SIMD_ATTR __attribute__((target("avx2,fma,f16c,bmi,bmi2,lzcnt,popcnt")))
#else
#define KEEL_SIMD_ATTR
#endif

#define KEEL_SIMD_INLINE KEEL_SIMD_ATTR KEEL_FORCE_INLINE

#define KEEL_SIMD_STRINGIFY_IMPL(x) #x
#define KEEL_SIMD_STRINGIFY(x) KEEL_SIMD_STRINGIFY_IMPL(x)
/// The target name of this translation unit as a string literal.
#define KEEL_SIMD_TARGET_STRING KEEL_SIMD_STRINGIFY(KEEL_SIMD_TARGET_NAME)
