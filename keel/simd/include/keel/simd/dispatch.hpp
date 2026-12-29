#pragma once

#include <keel/base/platform.hpp>

#include <cstdint>

// Runtime selection of the instruction-set target (docs/adr/0004). Modules compile their kernels
// once per target with keel_add_simd_kernels and pick the table for activeTarget() per block.
// Threads: activeTarget() is realtime-safe (one atomic load); overrides are for tests and tools.

namespace keel::base {
struct CpuFeatures;
}

namespace keel::simd {

enum class Target : uint8_t {
    Baseline = 0, ///< x86-64-v2 (SSE4.1) on x64, NEON on ARM64
    Avx2 = 1,     ///< AVX2 + FMA (x64 only)
    Count,
};

const char* targetName(Target target) noexcept KEEL_RT;

/// Whether this machine can execute code for the target.
bool isTargetSupported(Target target) noexcept;

/// The same question of a machine described by `features`: the decision itself, apart from the
/// detection, so that it can be put to machines this one is not. The avx2 target needs every
/// instruction set its units are compiled for (base::CpuFeatures::x86v3).
bool isTargetUsable(Target target, const base::CpuFeatures& features) noexcept;

/// The widest target this build compiled and this machine supports.
Target bestSupportedTarget() noexcept;

/// The target dispatch tables should use right now (override if set, else the best supported).
Target activeTarget() noexcept KEEL_RT;

/// Forces a target for tests and tools; an unsupported or uncompiled target falls back to Baseline.
/// Threads: Control, while no realtime thread is inside a block.
void overrideTarget(Target target) noexcept;
void clearTargetOverride() noexcept;

/// Whether the build compiled kernels for the target (independent of the machine).
constexpr bool isTargetCompiled(Target target) noexcept {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    return target == Target::Baseline || target == Target::Avx2;
#else
    return target == Target::Baseline;
#endif
}

} // namespace keel::simd
