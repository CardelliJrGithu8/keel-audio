#include <keel/simd/dispatch.hpp>

#include <keel/base/cpu.hpp>

#include <atomic>

namespace keel::simd {

namespace {

constexpr uint8_t kNoOverride = 0xFF;

Target detectBest() noexcept {
    if (isTargetCompiled(Target::Avx2) && isTargetSupported(Target::Avx2)) {
        return Target::Avx2;
    }
    return Target::Baseline;
}

// Detection runs its own cpuid queries so that this initialiser does not depend on the
// initialisation order of base's cached features.
const Target gBest = detectBest();
std::atomic<uint8_t> gOverride{kNoOverride};

} // namespace

const char* targetName(Target target) noexcept KEEL_RT {
    switch (target) {
    case Target::Baseline:
#if KEEL_ARCH_ARM64
        return "neon";
#else
        return "baseline";
#endif
    case Target::Avx2:
        return "avx2";
    case Target::Count:
        break;
    }
    return "unknown";
}

bool isTargetUsable(Target target, const base::CpuFeatures& features) noexcept {
    switch (target) {
    case Target::Baseline:
        return true;
    case Target::Avx2:
#if KEEL_ARCH_X64
        return features.x86v3();
#else
        static_cast<void>(features);
        return false;
#endif
    case Target::Count:
        break;
    }
    return false;
}

bool isTargetSupported(Target target) noexcept { return isTargetUsable(target, base::detectCpu()); }

Target bestSupportedTarget() noexcept { return gBest; }

Target activeTarget() noexcept KEEL_RT {
    const uint8_t override = gOverride.load(std::memory_order_acquire);
    if (override != kNoOverride) {
        return static_cast<Target>(override);
    }
    return gBest;
}

void overrideTarget(Target target) noexcept {
    if (!isTargetCompiled(target) || !isTargetSupported(target)) {
        target = Target::Baseline;
    }
    gOverride.store(static_cast<uint8_t>(target), std::memory_order_release);
}

void clearTargetOverride() noexcept { gOverride.store(kNoOverride, std::memory_order_release); }

} // namespace keel::simd
