#pragma once

#include <keel/base/platform.hpp>
#include <keel/simd/dispatch.hpp>

#include <cstdint>

// Per-target grain kernels (docs/GRAINS.md §5, docs/adr/0004). A batch is a fixed range of eight
// pool slots of one partition rendered lane-parallel: every lane carries its own source channels,
// addressing (a ring mask or a linear range with its gate), position (double), pitch ramp, age,
// envelope, pan, fade and window table, and the frames it renders as a start and an end within
// the call (a grain born inside the segment begins on its own frame); an empty slot is a silent
// lane, and a lane outside its span stays silent and frozen while the others run. The sinc
// kernels (M29) read the renderer's table through the batch: every lane gathers its own two rows.
// Because the lanes are the slots, the grouping (and so the order in which contributions are
// summed) depends on nothing the host decides, which keeps a render identical under every block
// plan and worker count. Bodies live in src/kernels/grain_kernels.cpp, compiled once per
// instruction-set target; grainKernels(target) returns the table for a target and grainKernels()
// the one for simd::activeTarget(). Every pointer type carries the realtime attribute so that
// annotated callers may call through it.

namespace keel::grains::detail {

/// Eight slots laid out lane by lane. The renderer fills it from the pool (sanitised) and reads
/// back position and age after the kernel ran. Every pointer of every lane must be readable,
/// silent lanes included (the renderer points them at a small zero source).
struct GrainBatch {
    static constexpr int kLanes = 8;
    double position[kLanes];
    double increment[kLanes];
    double incrementSpan[kLanes];
    double gateLow[kLanes];  ///< positions below it read as silence (rings: far below any position)
    double gateHigh[kLanes]; ///< positions above it read as silence (linear: the last frame)
    float age[kLanes];
    float phaseInc[kLanes];
    float ampBase[kLanes];
    float ampSpan[kLanes];
    float panBase[kLanes];
    float panSpan[kLanes];
    float fadeStep[kLanes];
    float start[kLanes];              ///< the frame of this call the lane begins on (silent and frozen before it)
    float end[kLanes];                ///< the frame it stops on (start == end: silent throughout)
    std::int32_t mask[kLanes];        ///< rings: capacity - 1, applied to every tap index; linear: -1
    const float* left[kLanes];        ///< the source channel feeding the left output
    const float* right[kLanes];       ///< the channel feeding the right output (the left one for mono sources)
    const float* windowTable[kLanes]; ///< dsp::WindowTable::data() per lane
    std::int32_t anyStereo;           ///< 0 when every lane's right channel is its left one: the kernel reads once
    const float* sincRows;            ///< the sinc kernels: dsp::SincTable::row(0), rows contiguous (M29); unused by the others
    std::int32_t sincOversample;      ///< the sinc kernels: the table's oversample (rows 0..oversample + 1 exist)
};

/// Renders `frames` frames of a batch into the two accumulators (added, not assigned), advancing
/// each lane for as long as it has frames left.
using RenderBatchFn = void (*)(GrainBatch& batch, const float* panTable, float* accLeft, float* accRight,
                               std::uint32_t frames) noexcept KEEL_RT;

struct GrainKernels {
    RenderBatchFn linear;        ///< two-point linear interpolation, eight lanes at once
    RenderBatchFn hermite;       ///< four-point Hermite interpolation, eight lanes at once
    RenderBatchFn sinc8;         ///< eight-tap windowed sinc from the batch's table (M29)
    RenderBatchFn sinc16;        ///< sixteen-tap windowed sinc
    /// The sparse editions: the same arithmetic one live lane at a time in scalar code and the
    /// same horizontal sum, bit-identical to the lane kernels on this target, cheaper when a
    /// batch holds only a few live lanes (a lane-parallel pass would mostly compute silence).
    RenderBatchFn linearSparse;
    RenderBatchFn hermiteSparse;
    RenderBatchFn sinc8Sparse;
    RenderBatchFn sinc16Sparse;
    const char* name;
};

const GrainKernels& grainKernels(simd::Target target) noexcept KEEL_RT;
const GrainKernels& grainKernels() noexcept KEEL_RT;

} // namespace keel::grains::detail
