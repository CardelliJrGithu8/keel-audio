// The lane kernels of keel/dsp for the DSP-unit conformance fixtures, compiled once per
// instruction-set target (keel_add_simd_kernels); ../lane_kernels.hpp selects a table. The bodies
// call dsp::lanes' steps exactly as a product's kernels do, and store every lane's output instead of
// summing the lanes, so a fixture compares each lane on its own.

#include "../lane_kernels.hpp"

#include <keel/dsp/detail/envelope_lane_kernels.hpp>
#include <keel/dsp/detail/voice_lane_kernels.hpp>

#include <cstdint>

namespace keel::conformance::KEEL_SIMD_TARGET_NAME {

using namespace keel::dsp::lanes::KEEL_SIMD_TARGET_NAME;

KEEL_SIMD_ATTR void envelopeTickImpl(dsp::AdsrLanes<kEnvelopeLanes>& lanes, int count, float* out) noexcept {
    adsrTickLanes(lanes, count, out);
}

template <dsp::Waveform W>
KEEL_SIMD_ATTR void voiceRenderImpl(dsp::OscillatorLanes<kVoiceLanes>& oscillator, dsp::SvfLanes<kVoiceLanes>& filter,
                                    float* const* out, std::uint32_t frames) noexcept {
    D4 phaseLo = D4::load(oscillator.phase);
    D4 phaseHi = D4::load(oscillator.phase + 4);
    const D4 incrementLo = D4::load(oscillator.increment);
    const D4 incrementHi = D4::load(oscillator.increment + 4);
    const F8 width = F8::broadcast(oscillator.width);
    const F8 a1 = F8::load(filter.a1);
    const F8 a2 = F8::load(filter.a2);
    const F8 a3 = F8::load(filter.a3);
    F8 ic1 = F8::load(filter.ic1);
    F8 ic2 = F8::load(filter.ic2);
    float lanes[kVoiceLanes];
    for (std::uint32_t f = 0; f < frames; ++f) {
        const F8 sample = oscillatorTick<W>(phaseLo, phaseHi, incrementLo, incrementHi, width);
        const F8 lowpass = svfLowpass(a1, a2, a3, ic1, ic2, sample);
        lowpass.store(lanes);
        for (int lane = 0; lane < kVoiceLanes; ++lane) {
            out[lane][f] = lanes[lane];
        }
    }
    phaseLo.store(oscillator.phase);
    phaseHi.store(oscillator.phase + 4);
    ic1.store(filter.ic1);
    ic2.store(filter.ic2);
    simd::finishKernel();
}

// The table's entries are plain functions with the realtime attribute that call the target-attributed
// bodies, as keel/mod's kernels do.
void envelopeTick(dsp::AdsrLanes<kEnvelopeLanes>& lanes, int count, float* out) noexcept KEEL_RT {
    envelopeTickImpl(lanes, count, out);
}

void renderSine(dsp::OscillatorLanes<kVoiceLanes>& oscillator, dsp::SvfLanes<kVoiceLanes>& filter, float* const* out,
                std::uint32_t frames) noexcept KEEL_RT {
    voiceRenderImpl<dsp::Waveform::Sine>(oscillator, filter, out, frames);
}

void renderSaw(dsp::OscillatorLanes<kVoiceLanes>& oscillator, dsp::SvfLanes<kVoiceLanes>& filter, float* const* out,
               std::uint32_t frames) noexcept KEEL_RT {
    voiceRenderImpl<dsp::Waveform::Saw>(oscillator, filter, out, frames);
}

void renderPulse(dsp::OscillatorLanes<kVoiceLanes>& oscillator, dsp::SvfLanes<kVoiceLanes>& filter, float* const* out,
                 std::uint32_t frames) noexcept KEEL_RT {
    voiceRenderImpl<dsp::Waveform::Pulse>(oscillator, filter, out, frames);
}

void renderTriangle(dsp::OscillatorLanes<kVoiceLanes>& oscillator, dsp::SvfLanes<kVoiceLanes>& filter, float* const* out,
                    std::uint32_t frames) noexcept KEEL_RT {
    voiceRenderImpl<dsp::Waveform::Triangle>(oscillator, filter, out, frames);
}

const LaneKernels kTable{&envelopeTick, {&renderSine, &renderSaw, &renderPulse, &renderTriangle}, KEEL_SIMD_TARGET_STRING};

const LaneKernels& table() noexcept KEEL_RT { return kTable; }

} // namespace keel::conformance::KEEL_SIMD_TARGET_NAME
