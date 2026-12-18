#include <keel/audio/detail/kernels.hpp>

namespace keel::audio::detail {

namespace baseline {
const Kernels& table() noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
const Kernels& table() noexcept KEEL_RT;
}
#endif

const Kernels& kernels(simd::Target target) noexcept KEEL_RT {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2) {
        return avx2::table();
    }
#else
    static_cast<void>(target);
#endif
    return baseline::table();
}

const Kernels& kernels() noexcept KEEL_RT { return kernels(simd::activeTarget()); }

} // namespace keel::audio::detail
