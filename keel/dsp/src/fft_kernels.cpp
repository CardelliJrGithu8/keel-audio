#include <keel/dsp/detail/fft_kernels.hpp>

namespace keel::dsp::detail {

namespace baseline {
const FftKernels& table() noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
const FftKernels& table() noexcept KEEL_RT;
}
#endif

const FftKernels& fftKernels(simd::Target target) noexcept KEEL_RT {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2) {
        return avx2::table();
    }
#else
    static_cast<void>(target);
#endif
    return baseline::table();
}

const FftKernels& fftKernels() noexcept KEEL_RT { return fftKernels(simd::activeTarget()); }

} // namespace keel::dsp::detail
