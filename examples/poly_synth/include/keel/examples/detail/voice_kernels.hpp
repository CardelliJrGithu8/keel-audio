#pragma once

#include <keel/base/platform.hpp>
#include <keel/dsp/voice_lanes.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstdint>

// Per-target voice kernels of the poly synth (docs/MODULATION.md §5, docs/adr/0004): a chunk of
// eight voices is one batch, lane by lane, rendered over a control segment into the chunk's mix
// accumulators. The oscillator and filter lanes come from dsp::OscillatorLanes / dsp::SvfLanes,
// set per voice at the ticks; the kernels (src/kernels/voice_kernels.cpp, compiled once per
// instruction-set target) advance every lane at once and sum the lanes into the mix per frame,
// so the batching changes the summation order of a chunk's voices and nothing else.
// voiceKernels(target) returns the table for a target, voiceKernels() the one for
// simd::activeTarget(). Every pointer type carries the realtime attribute.

namespace keel::examples::detail {

/// Eight voices, one per lane, and their stereo gains (0 for a voice that is not sounding).
struct VoiceBatch {
    static constexpr int kLanes = 8;
    dsp::OscillatorLanes<kLanes> oscillator;
    dsp::SvfLanes<kLanes> filter;
    float left[kLanes];
    float right[kLanes];
};

/// Renders frames [start, end) of a batch into the two accumulators (added, not assigned),
/// advancing every lane.
using RenderBatchFn = void (*)(VoiceBatch& batch, float* mixLeft, float* mixRight, std::uint32_t start, std::uint32_t end) noexcept KEEL_RT;

struct VoiceKernels {
    RenderBatchFn render[4]; ///< by dsp::Waveform
    const char* name;
};

const VoiceKernels& voiceKernels(simd::Target target) noexcept KEEL_RT;
const VoiceKernels& voiceKernels() noexcept KEEL_RT;

} // namespace keel::examples::detail
