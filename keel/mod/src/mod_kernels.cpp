#include <keel/mod/detail/mod_kernels.hpp>

namespace keel::mod::detail {

namespace baseline {
const ModKernels& table() noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
const ModKernels& table() noexcept KEEL_RT;
}
#endif

const ModKernels& modKernels(simd::Target target) noexcept KEEL_RT {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2) {
        return avx2::table();
    }
#else
    static_cast<void>(target);
#endif
    return baseline::table();
}

const ModKernels& modKernels() noexcept KEEL_RT { return modKernels(simd::activeTarget()); }

} // namespace keel::mod::detail
