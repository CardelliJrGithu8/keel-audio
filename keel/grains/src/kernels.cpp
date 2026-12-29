#include <keel/grains/detail/kernels.hpp>

namespace keel::grains::detail {

namespace baseline {
const GrainKernels& table() noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
const GrainKernels& table() noexcept KEEL_RT;
}
#endif

const GrainKernels& grainKernels(simd::Target target) noexcept KEEL_RT {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2) {
        return avx2::table();
    }
#else
    static_cast<void>(target);
#endif
    return baseline::table();
}

const GrainKernels& grainKernels() noexcept KEEL_RT { return grainKernels(simd::activeTarget()); }

} // namespace keel::grains::detail
