#pragma once

#include <keel/audio/view.hpp>
#include <keel/base/result.hpp>
#include <keel/base/roles.hpp>
#include <keel/base/types.hpp>
#include <keel/dsp/sinc_table.hpp>
#include <keel/dsp/window.hpp>
#include <keel/grains/config.hpp>
#include <keel/grains/detail/kernels.hpp>
#include <keel/grains/pool.hpp>
#include <keel/grains/source.hpp>

#include <array>
#include <cstdint>
#include <optional>
#include <vector>

// The grain renderer (docs/GRAINS.md §5): the framework's hottest loop. Per grain per frame:
//
//   phase = clamp01(age * windowPhaseInc); w = bank.table(windowIndex).at(phase)
//   env = fade * w * lerp(ampStart, ampEnd, phase); pan -> (gL, gR) constant power from a table
//   sL = interp.read(source[0], position); sR = interp.read(source[1], position) (or sL)
//   acc[0][f] += sL * env * gL; acc[1][f] += sR * env * gR
//   position += lerp(increment, incrementEnd, phase); age += 1
//
// Two paths render that loop. The scalar path (one grain, all its frames) is the reference; the
// batched path (M20, Config::batchGrains, Linear and Hermite4) renders a partition eight
// consecutive slots at a time, one slot per lane (an empty or finished slot is a silent lane),
// through the per-target kernels of detail/kernels.hpp: the same arithmetic in the same order
// per lane, so the two agree to rounding and write back the same positions and ages. Lanes are
// slots, so the order in which contributions are summed depends on nothing the host decides
// and the output stays independent of the block plan and of the worker count (a first version
// packed live grains as they came, and a grain that died mid-segment kept its lane until the
// segment ended, which differed by plan). The interpolation policy is chosen once per partition per
// segment, never per sample. Grains render into per-partition accumulators summed in ascending
// partition order (the fixed reduction order of ADR-0009). Memory safety is the renderer's: every
// read position is clamped into the source and gated to silence outside it, a grain whose source
// changed version or went empty is faded rather than allowed to read reclaimed memory, and every
// value taken from the pool is sanitised (NaN, magnitudes) before the arithmetic.
//
// A grain renders exactly ceil(lengthFrames - age) more frames and is then flagged Dead; never
// a frame early or late, never across a segment boundary. A grain born inside a segment
// (GrainParams::birthFrame past the segment's first frame) starts at its own frame in both
// paths: the frames before it are silence and the grain does not age, so a segment renders
// once however many births it holds (M21; the engine used to split it at every birth).
//
// A partition run as a task of a job (renderPartition's `job`) checks before each grain of the
// scalar loop and each batch of the batched one whether the job was given up
// (rt::TaskSet::abandoned) and stops there: every grain before the check rendered and wrote back,
// none after it touched (docs/GRAINS.md §5).

namespace keel::rt {
class TaskSet;
} // namespace keel::rt

namespace keel::grains {

class Renderer {
public:
    static constexpr float kMaxAmplitude = 1.0e4f;        ///< +80 dB; beyond it and NaN are clamped
    static constexpr double kMaxPosition = 1.0e12;        ///< source frames
    static constexpr double kMaxIncrement = 1.0e9;        ///< source frames per output frame
    static constexpr float kMaxGrainFrames = 16777216.0f; ///< 2^24: where a float stops counting frames
    static constexpr std::uint32_t kPanTableSteps = 512;

    [[nodiscard]] static constexpr std::uint32_t guardFramesFor(Interpolation interpolation) noexcept {
        switch (interpolation) {
        case Interpolation::Linear:
            return 1;
        case Interpolation::Hermite4:
            return 2;
        case Interpolation::Sinc8:
            return 4;
        case Interpolation::Sinc16:
            return 8;
        }
        return 8;
    }

    /// Sizes the per-partition accumulators (partitions x max(outputChannels, 2) x maxFrames),
    /// the pan table and, for the sinc policies, the sinc table. Non-realtime; idempotent.
    [[nodiscard]] base::Status prepare(const base::NonRealtime& nrt, const Config& config, base::Frames maxFrames);
    /// Clears the accumulators. Realtime-safe.
    void reset() noexcept;
    void release() noexcept;

    /// Renders every active grain of `pool` into frames [0, frames) of `output`, which are fully
    /// overwritten. Output channels beyond the second are cleared. Serial: every partition on
    /// the calling thread, then the reduction. `segmentStart` is the absolute frame of frame 0:
    /// a grain born later starts at its own frame, one born past the end waits. Realtime-safe.
    void render(GrainPool& pool, const SourceViews& sources, const dsp::WindowBank& windows, audio::View<float> output,
                base::Frames frames, base::SamplePosition segmentStart = 0) noexcept;
    /// Renders the grains of one partition into that partition's own accumulator; touches no
    /// state shared with any other partition, so partitions may run on different threads. With
    /// `job`, the task set it runs in, the partition stops at the first grain or batch it finds
    /// that job abandoned, touching nothing after it (its accumulator then holds no result).
    void renderPartition(GrainPool& pool, std::uint32_t partition, const SourceViews& sources,
                         const dsp::WindowBank& windows, base::Frames frames, base::SamplePosition segmentStart = 0,
                         const rt::TaskSet* job = nullptr) noexcept;
    /// Sums the accumulators into frames [0, frames) of `output` in ascending partition order,
    /// overwriting them; partitions no grain wrote to are skipped (exact: they hold +0).
    void reduceInto(audio::View<float> output, base::Frames frames) noexcept;

    [[nodiscard]] bool isPrepared() const noexcept { return partitions_ != 0; }
    [[nodiscard]] std::uint32_t partitionCount() const noexcept { return partitions_; }
    [[nodiscard]] std::uint32_t grainsPerPartition() const noexcept { return grainsPerPartition_; }
    [[nodiscard]] std::uint32_t partitionBegin(std::uint32_t partition) const noexcept;
    [[nodiscard]] std::uint32_t partitionEnd(std::uint32_t partition) const noexcept;
    [[nodiscard]] std::uint32_t outputChannels() const noexcept { return channels_; }
    [[nodiscard]] base::Frames maxFrames() const noexcept { return maxFrames_; }
    [[nodiscard]] Interpolation interpolation() const noexcept { return interpolation_; }
    /// Whether grains render in batches through the per-target kernels (every policy since M29).
    [[nodiscard]] bool batching() const noexcept { return batching_; }
    /// Batches rendered since prepare(): the per-partition counts summed, so read it between
    /// blocks, not while partitions are being rendered (a diagnostic).
    [[nodiscard]] std::uint64_t batchesRendered() const noexcept;
    /// Constant-power pan gains for pan in [-1, 1] (clamped; NaN reads as hard left):
    /// gainLeft = cos(t), gainRight = sin(t), t = (pan + 1) pi / 4; the extremes are exact.
    void panGains(float pan, float& gainLeft, float& gainRight) const noexcept;

private:
    template <class Interp>
    void renderRange(const Interp& interp, GrainPool& pool, std::uint32_t begin, std::uint32_t end,
                     const SourceViews& sources, const dsp::WindowBank& windows, float* accLeft, float* accRight,
                     base::Frames frames, base::SamplePosition segmentStart, std::uint8_t& touched,
                     const rt::TaskSet* job) noexcept;
    void renderRangeBatched(const detail::GrainKernels& kernels, GrainPool& pool, std::uint32_t begin, std::uint32_t end,
                            const SourceViews& sources, const dsp::WindowBank& windows, float* accLeft, float* accRight,
                            base::Frames frames, base::SamplePosition segmentStart, std::uint8_t& touched,
                            std::uint32_t& batches, const rt::TaskSet* job) noexcept;
    [[nodiscard]] float* accumulatorFor(std::uint32_t partition, std::uint32_t channel) noexcept {
        return accumulators_.data() + (static_cast<std::size_t>(partition) * accChannels_ + channel) * stride_;
    }
    void buildPanTable() noexcept;

    std::array<float, 2 * (kPanTableSteps + 2)> panTable_{};
    std::vector<float> accumulators_;  ///< [partition][channel][frame], channel rows `stride_` apart
    std::vector<std::uint8_t> touched_; ///< 1 when a grain wrote into that partition this segment
    std::vector<std::uint32_t> batchCounts_; ///< batches rendered per partition, by whichever thread rendered it
    std::optional<dsp::SincTable> sincTable_;
    std::uint32_t partitions_ = 0;
    std::uint32_t grainsPerPartition_ = 0;
    std::uint32_t maxGrains_ = 0;
    std::uint32_t channels_ = 0;    ///< Config::outputChannels
    std::uint32_t accChannels_ = 0; ///< max(channels_, 2): the renderer is stereo
    base::Frames maxFrames_ = 0;
    std::size_t stride_ = 0;
    Interpolation interpolation_ = Interpolation::Hermite4;
    bool batching_ = false;
};

} // namespace keel::grains
