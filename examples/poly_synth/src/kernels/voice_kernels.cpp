// The poly synth's voice batch kernels, compiled once per instruction-set target
// (keel_add_simd_kernels); the dispatcher in ../voice_kernels.cpp selects a table. Eight voices
// per batch, one lane each: the oscillator and filter lanes step through dsp::lanes, which follow
// the scalar PolyBlepOscillator and svfTick expression for expression, and the lanes' samples are
// summed into the chunk's mix per frame in the target's horizontal order.

#include <keel/examples/detail/voice_kernels.hpp>

#include <keel/dsp/detail/voice_lane_kernels.hpp>

#include <cstdint>

namespace keel::examples::detail::KEEL_SIMD_TARGET_NAME {

using namespace keel::dsp::lanes::KEEL_SIMD_TARGET_NAME;

template <dsp::Waveform W>
KEEL_SIMD_ATTR void renderBatchImpl(VoiceBatch& batch, float* mixLeft, float* mixRight, std::uint32_t start, std::uint32_t end) noexcept {
    D4 phaseLo = D4::load(batch.oscillator.phase);
    D4 phaseHi = D4::load(batch.oscillator.phase + 4);
    const D4 incrementLo = D4::load(batch.oscillator.increment);
    const D4 incrementHi = D4::load(batch.oscillator.increment + 4);
    const F8 width = F8::broadcast(batch.oscillator.width);
    const F8 a1 = F8::load(batch.filter.a1);
    const F8 a2 = F8::load(batch.filter.a2);
    const F8 a3 = F8::load(batch.filter.a3);
    F8 ic1 = F8::load(batch.filter.ic1);
    F8 ic2 = F8::load(batch.filter.ic2);
    const F8 left = F8::load(batch.left);
    const F8 right = F8::load(batch.right);
    for (std::uint32_t f = start; f < end; ++f) {
        const F8 sample = oscillatorTick<W>(phaseLo, phaseHi, incrementLo, incrementHi, width);
        const F8 lp = svfLowpass(a1, a2, a3, ic1, ic2, sample);
        mixLeft[f] += simd::horizontalSum(lp * left);
        mixRight[f] += simd::horizontalSum(lp * right);
    }
    phaseLo.store(batch.oscillator.phase);
    phaseHi.store(batch.oscillator.phase + 4);
    ic1.store(batch.filter.ic1);
    ic2.store(batch.filter.ic2);
    simd::finishKernel();
}

void renderSine(VoiceBatch& batch, float* mixLeft, float* mixRight, std::uint32_t start, std::uint32_t end) noexcept KEEL_RT {
    renderBatchImpl<dsp::Waveform::Sine>(batch, mixLeft, mixRight, start, end);
}

void renderSaw(VoiceBatch& batch, float* mixLeft, float* mixRight, std::uint32_t start, std::uint32_t end) noexcept KEEL_RT {
    renderBatchImpl<dsp::Waveform::Saw>(batch, mixLeft, mixRight, start, end);
}

void renderPulse(VoiceBatch& batch, float* mixLeft, float* mixRight, std::uint32_t start, std::uint32_t end) noexcept KEEL_RT {
    renderBatchImpl<dsp::Waveform::Pulse>(batch, mixLeft, mixRight, start, end);
}

void renderTriangle(VoiceBatch& batch, float* mixLeft, float* mixRight, std::uint32_t start, std::uint32_t end) noexcept KEEL_RT {
    renderBatchImpl<dsp::Waveform::Triangle>(batch, mixLeft, mixRight, start, end);
}

const VoiceKernels kTable{{&renderSine, &renderSaw, &renderPulse, &renderTriangle}, KEEL_SIMD_TARGET_STRING};

const VoiceKernels& table() noexcept KEEL_RT { return kTable; }

} // namespace keel::examples::detail::KEEL_SIMD_TARGET_NAME
