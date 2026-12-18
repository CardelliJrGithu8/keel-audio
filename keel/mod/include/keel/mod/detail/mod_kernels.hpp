#pragma once

#include <keel/base/platform.hpp>
#include <keel/dsp/envelope_lanes.hpp>
#include <keel/mod/matrix.hpp>
#include <keel/mod/voice_slot.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstdint>

// The modulation runtime's per-target kernels (docs/MODULATION.md §3, docs/adr/0004): a per-voice
// envelope source ticks as lanes (dsp::AdsrLanes, eight voices per vector), and a per-voice
// destination sums its terms for eight voices at once. The kernels (src/kernels/mod_kernels.cpp,
// compiled once per instruction-set target) follow the scalar path expression for expression, so
// the batching changes who computes a voice's values, never the values: the runtime's scalar path
// stays as the reference edition (Runtime::setBatching) and the tests hold the two to bit
// identity on every target. modKernels(target) returns the table for a target, modKernels() the
// one for simd::activeTarget(). Every pointer type carries the realtime attribute.

namespace keel::mod::detail {

/// One term of a per-voice destination, flattened for the sum kernel.
struct SumTerm {
    const float* values = nullptr; ///< the source's value: per voice (voice-major), or one value broadcast
    bool broadcast = false;        ///< a global source: *values for every voice
    std::uint8_t mode = 0;         ///< 0: as is; 1: (v + 1) * 0.5 (a bipolar source, unipolar); 2: v * 2 - 1 (unipolar, bipolar)
    Curve curve = Curve::Linear;
    float depth = 0.0f;
};

/// Ticks the first `voices` lanes of a source's envelopes and writes their levels to `out`.
using EnvelopeTickFn = void (*)(dsp::AdsrLanes<kMaxVoices>& lanes, std::uint32_t voices, float* out) noexcept KEEL_RT;
/// Sums `count` terms for the first `voices` voices into `out` (a voice whose `active` entry is
/// 0 sums to 0), shaping each term as mod::shape does.
using SumTermsFn = void (*)(const SumTerm* terms, std::uint32_t count, const float* active, std::uint32_t voices, float* out) noexcept KEEL_RT;

struct ModKernels {
    EnvelopeTickFn envelopeTick;
    SumTermsFn sumTerms;
    const char* name;
};

const ModKernels& modKernels(simd::Target target) noexcept KEEL_RT;
const ModKernels& modKernels() noexcept KEEL_RT;

} // namespace keel::mod::detail
