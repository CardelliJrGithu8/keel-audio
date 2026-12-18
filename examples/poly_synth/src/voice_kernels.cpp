#include <keel/examples/detail/voice_kernels.hpp>

namespace keel::examples::detail {

namespace baseline {
const VoiceKernels& table() noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
const VoiceKernels& table() noexcept KEEL_RT;
}
#endif

const VoiceKernels& voiceKernels(simd::Target target) noexcept KEEL_RT {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2) {
        return avx2::table();
    }
#else
    static_cast<void>(target);
#endif
    return baseline::table();
}

const VoiceKernels& voiceKernels() noexcept KEEL_RT { return voiceKernels(simd::activeTarget()); }

} // namespace keel::examples::detail
