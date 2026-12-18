#pragma once

#include <keel/base/platform.hpp>
#include <keel/dsp/envelope_lanes.hpp>
#include <keel/dsp/voice_lanes.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstdint>

// The lane kernels of keel/dsp (detail/envelope_lane_kernels.hpp, detail/voice_lane_kernels.hpp)
// compiled once per instruction-set target for the DSP-unit conformance fixtures
// (kernels/lane_kernels.cpp, through keel_add_simd_kernels), the way a product compiles them: the
// fixtures reach the units' real per-target steps through a table of realtime function pointers.

namespace keel::conformance {

inline constexpr int kEnvelopeLanes = 16;
inline constexpr int kVoiceLanes = 8;

/// One tick of the first `count` envelope lanes (dsp::lanes::adsrTickLanes), the levels into `out`.
using EnvelopeLanesTickFn = void (*)(dsp::AdsrLanes<kEnvelopeLanes>& lanes, int count, float* out) noexcept KEEL_RT;

/// `frames` samples of eight oscillator lanes into eight filter lanes (dsp::lanes::oscillatorTick and
/// svfLowpass), lane l's low-pass output into out[l]; the phases and integrator states advance.
using VoiceLanesRenderFn = void (*)(dsp::OscillatorLanes<kVoiceLanes>& oscillator, dsp::SvfLanes<kVoiceLanes>& filter,
                                    float* const* out, std::uint32_t frames) noexcept KEEL_RT;

struct LaneKernels {
    EnvelopeLanesTickFn envelopeTick;
    VoiceLanesRenderFn voiceRender[4]; ///< by dsp::Waveform
    const char* name;
};

namespace baseline {
const LaneKernels& table() noexcept KEEL_RT;
}
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
namespace avx2 {
const LaneKernels& table() noexcept KEEL_RT;
}
#endif

/// The table compiled for `target` (Baseline for a target this build did not compile).
inline const LaneKernels& laneKernels(simd::Target target) noexcept KEEL_RT {
#if KEEL_ARCH_X64 && !defined(KEEL_SIMD_BASELINE_AVX2)
    if (target == simd::Target::Avx2) {
        return avx2::table();
    }
#else
    static_cast<void>(target);
#endif
    return baseline::table();
}

} // namespace keel::conformance
