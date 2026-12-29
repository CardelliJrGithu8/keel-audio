#include <keel/grains/renderer.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/interpolation.hpp>
#include <keel/dsp/math.hpp>
#include <keel/rt/task_set.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numbers>

namespace keel::grains {
namespace {

// Sanitisers: one-sided comparisons so NaN lands on a documented finite value and the compiler
// emits conditional moves rather than branches.

[[nodiscard]] inline float clampUnit(float x) noexcept {
    const float low = (x > 0.0f) ? x : 0.0f;
    return (low < 1.0f) ? low : 1.0f;
}

[[nodiscard]] inline float sanitiseAmplitude(float x) noexcept {
    const float finite = std::isnan(x) ? 0.0f : x;
    const float low = (finite > -Renderer::kMaxAmplitude) ? finite : -Renderer::kMaxAmplitude;
    return (low < Renderer::kMaxAmplitude) ? low : Renderer::kMaxAmplitude;
}

[[nodiscard]] inline float sanitiseAge(float x) noexcept {
    const float low = (x > 0.0f) ? x : 0.0f;
    return (low < Renderer::kMaxGrainFrames) ? low : Renderer::kMaxGrainFrames;
}

[[nodiscard]] inline float sanitiseLength(float x) noexcept {
    const float low = (x > 0.0f) ? x : 0.0f;
    return (low < Renderer::kMaxGrainFrames) ? low : Renderer::kMaxGrainFrames;
}

[[nodiscard]] inline double sanitisePosition(double x) noexcept {
    const double finite = std::isnan(x) ? 0.0 : x;
    const double low = (finite > -Renderer::kMaxPosition) ? finite : -Renderer::kMaxPosition;
    return (low < Renderer::kMaxPosition) ? low : Renderer::kMaxPosition;
}

[[nodiscard]] inline double sanitiseIncrement(double x) noexcept {
    const double finite = std::isnan(x) ? 0.0 : x;
    const double low = (finite > -Renderer::kMaxIncrement) ? finite : -Renderer::kMaxIncrement;
    return (low < Renderer::kMaxIncrement) ? low : Renderer::kMaxIncrement;
}

[[nodiscard]] inline double clampReadPosition(double pos, double maxPosition) noexcept {
    const double low = (pos > 0.0) ? pos : 0.0;
    return (low < maxPosition) ? low : maxPosition;
}

inline void panGainsFromTable(const float* table, float pan, float& gainLeft, float& gainRight) noexcept {
    const float low = (pan > -1.0f) ? pan : -1.0f;
    const float clamped = (low < 1.0f) ? low : 1.0f;
    const float x = (clamped + 1.0f) * (0.5f * static_cast<float>(Renderer::kPanTableSteps));
    const int i = static_cast<int>(x); // 0 .. kPanTableSteps
    const float t = x - static_cast<float>(i);
    const float* const e = table + 2 * static_cast<std::ptrdiff_t>(i);
    gainLeft = e[0] + t * (e[2] - e[0]);
    gainRight = e[1] + t * (e[3] - e[1]);
}

/// An interpolation policy bound to a source's addressing mode. Linear memory: the position
/// is clamped into the sample and the result gated to zero when the unclamped position was
/// outside it. Ring: wraps modularly. Both branch-free and safe for any position.
template <class Interp, bool Ring>
struct SourceReader {
    Interp interp;
    double maxPosition;
    std::uint32_t mask;

    [[nodiscard]] float read(const float* channel, double pos) const noexcept {
        if constexpr (Ring) {
            return interp.readWrapped(channel, mask, sanitisePosition(pos));
        } else {
            const float gate = (pos >= 0.0 && pos <= maxPosition) ? 1.0f : 0.0f;
            return gate * interp.read(channel, clampReadPosition(pos, maxPosition));
        }
    }
};

struct GrainWork {
    double position = 0.0;
    double increment = 0.0;
    double incrementSpan = 0.0;
    float age = 0.0f;
    float phaseInc = 0.0f;
    float ampBase = 0.0f;
    float ampSpan = 0.0f;
    float panBase = 0.0f;
    float panSpan = 0.0f;
    float fadeStep = 0.0f;
};

/// The scalar inner loop: one grain, `frames` frames, into one partition's accumulator. Nothing
/// in here divides, calls a transcendental or dereferences a function pointer. The batch kernels
/// (src/kernels/grain_kernels.cpp) follow it operation for operation.
template <class Reader, bool StereoRead>
void renderGrain(const Reader& reader, GrainWork& grain, const dsp::WindowTable& window, const float* panTable,
                 const float* channelLeft, [[maybe_unused]] const float* channelRight, float* accLeft, float* accRight,
                 base::Frames frames) noexcept {
    double position = grain.position;
    float age = grain.age;
    float fade = 1.0f;
    const double increment = grain.increment;
    const double incrementSpan = grain.incrementSpan;
    const float phaseInc = grain.phaseInc;
    const float ampBase = grain.ampBase;
    const float ampSpan = grain.ampSpan;
    const float panBase = grain.panBase;
    const float panSpan = grain.panSpan;
    const float fadeStep = grain.fadeStep;
    for (base::Frames f = 0; f < frames; ++f) {
        const float phase = clampUnit(age * phaseInc);
        const float envelope = fade * window.at(phase) * (ampBase + ampSpan * phase);
        float gainLeft = 0.0f;
        float gainRight = 0.0f;
        panGainsFromTable(panTable, panBase + panSpan * phase, gainLeft, gainRight);
        const float sampleLeft = reader.read(channelLeft, position);
        float sampleRight = sampleLeft;
        if constexpr (StereoRead) {
            sampleRight = reader.read(channelRight, position);
        }
        accLeft[f] += sampleLeft * envelope * gainLeft;
        accRight[f] += sampleRight * envelope * gainRight;
        position += increment + incrementSpan * static_cast<double>(phase);
        age += 1.0f;
        fade -= fadeStep;
    }
    grain.position = position;
    grain.age = age;
}

/// A batch with this many live lanes or fewer renders through the kernel's sparse edition (one
/// live lane at a time, bit-identical to the lanes): the lanes cost the same whether one or
/// eight are live, and on Raptor Lake the crossover lies around three.
constexpr int kSparseLanes = 3;

/// What a silent lane reads: a phase-0 window, a position of kSilentPosition into these frames
/// (deep enough for a sixteen-tap read on either side) and no gain.
alignas(64) constexpr float kSilentSource[32] = {};
constexpr double kSilentPosition = 8.0;

/// The pool's hot arrays, taken once per range.
struct PoolArrays {
    double* positions;
    const double* increments;
    const double* incrementEnds;
    float* ages;
    const float* lengths;
    const float* phaseIncs;
    const float* ampStarts;
    const float* ampEnds;
    const float* panStarts;
    const float* panEnds;
    const std::uint16_t* windowIndices;
    const std::uint8_t* slots;
    const std::uint64_t* versions;
    std::uint8_t* flags;
    const base::SamplePosition* births;
};

[[nodiscard]] PoolArrays arraysOf(GrainPool& pool) noexcept {
    return PoolArrays{pool.position(),  pool.increment(), pool.incrementEnd(), pool.age(),      pool.lengthFrames(),
                      pool.windowPhaseInc(), pool.ampStart(), pool.ampEnd(),   pool.panStart(), pool.panEnd(),
                      pool.windowIndex(), pool.source(),    pool.sourceVersion(), pool.flags(), pool.birthFrame()};
}

/// What one grain needs for this segment, the same for both render paths.
struct GrainStart {
    GrainWork work;
    const SourceView* view = nullptr;
    const dsp::WindowTable* window = nullptr;
    base::Frames start = 0; ///< the segment frame the grain begins on (its birth frame, or 0)
    base::Frames toRender = 0;
    bool dies = true;
    bool stereoRead = false;
    std::uint8_t flags = 0;
};

/// The per-grain preamble shared by the scalar and the batched paths: skips inactive and dead
/// grains, retires a grain whose source went away, marks a replaced source as fading, sanitises
/// every value taken from the pool and decides where in the segment the grain starts (its birth
/// frame when that lies inside the segment), how many frames it renders and whether it dies.
/// False when nothing renders; the flags are final then, except for a grain born past the
/// segment, which waits untouched.
[[nodiscard]] bool beginGrain(const PoolArrays& a, std::uint32_t k, const SourceViews& sources, const dsp::WindowBank& windows,
                              base::Frames frames, base::SamplePosition segmentStart, bool monoOutput,
                              GrainStart& start) noexcept {
    std::uint8_t grainFlags = a.flags[k];
    if ((grainFlags & kGrainActive) == 0u || (grainFlags & kGrainDead) != 0u) {
        return false;
    }
    base::Frames startFrame = 0;
    const base::SamplePosition born = a.births[k];
    if (born > segmentStart) {
        const base::SamplePosition ahead = born - segmentStart;
        if (ahead >= static_cast<base::SamplePosition>(frames)) {
            return false; // not due yet: nothing renders and nothing changes
        }
        startFrame = static_cast<base::Frames>(ahead);
    }
    const base::Frames span = frames - startFrame;
    const SourceView& view = sources.at(a.slots[k]);
    if (view.isEmpty()) {
        a.flags[k] = static_cast<std::uint8_t>(grainFlags | kGrainFading | kGrainDead); // nothing to read: retire
        return false;
    }
    if (view.version != a.versions[k]) {
        grainFlags |= kGrainFading; // replaced under the grain: fade out of the new view
    }
    const bool fading = (grainFlags & kGrainFading) != 0u;
    const float age = sanitiseAge(a.ages[k]);
    const float length = sanitiseLength(a.lengths[k]);
    const double remaining = static_cast<double>(length) - static_cast<double>(age);
    base::Frames toRender = 0;
    bool dies = true;
    if (remaining > 0.0) {
        if (remaining <= static_cast<double>(span)) {
            const std::int64_t whole = dsp::fastFloor(remaining);
            const std::int64_t ceiling = whole + ((static_cast<double>(whole) < remaining) ? 1 : 0);
            toRender = static_cast<base::Frames>(ceiling);
        } else {
            toRender = span;
            dies = false;
        }
    }
    if (fading) {
        dies = true;
    }
    if (toRender == 0) {
        a.flags[k] = dies ? static_cast<std::uint8_t>(grainFlags | kGrainDead) : grainFlags;
        return false;
    }
    const std::uint16_t rawWindow = a.windowIndices[k];
    const std::uint16_t windowIndex = static_cast<int>(rawWindow) < dsp::WindowBank::IndexCount ? rawWindow : std::uint16_t{0};
    start.window = &windows.table(windowIndex);
    start.view = &view;
    start.start = startFrame;
    start.toRender = toRender;
    start.dies = dies;
    start.flags = grainFlags;
    start.stereoRead = view.numChannels > 1 && !monoOutput;
    GrainWork& work = start.work;
    work.position = sanitisePosition(a.positions[k]);
    const double increment = sanitiseIncrement(a.increments[k]);
    work.increment = increment;
    work.incrementSpan = sanitiseIncrement(a.incrementEnds[k]) - increment;
    work.age = age;
    work.phaseInc = a.phaseIncs[k];
    const float ampStart = sanitiseAmplitude(a.ampStarts[k]);
    work.ampBase = ampStart;
    work.ampSpan = sanitiseAmplitude(a.ampEnds[k]) - ampStart;
    const float panStart = monoOutput ? -1.0f : a.panStarts[k];
    work.panBase = panStart;
    work.panSpan = monoOutput ? 0.0f : (a.panEnds[k] - panStart);
    // A fading grain reaches silence on the last frame of its span of this segment.
    work.fadeStep = fading ? (span > 1 ? 1.0f / static_cast<float>(span - 1) : 1.0f) : 0.0f;
    return true;
}

/// True when the job a partition runs in was given up: the partition stops, so a late
/// participant writes no further grain and reads no further source (docs/GRAINS.md §5).
[[nodiscard]] inline bool givenUp(const rt::TaskSet* job) noexcept {
    return job != nullptr && job->abandoned();
}

} // namespace

base::Status Renderer::prepare(const base::NonRealtime& nrt, const Config& config, base::Frames maxFrames) {
    static_cast<void>(nrt);
    release();
    const base::Status valid = config.validate();
    if (!valid.ok()) {
        return valid;
    }
    if (maxFrames == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "Renderer: maxFrames must be > 0");
    }
    const std::uint32_t guard = guardFramesFor(config.interpolation);
    if (guard > static_cast<std::uint32_t>(dsp::interp::kMaxGuardFrames)) {
        return base::baseError(base::BaseError::Unsupported, "Renderer: interpolation needs more guard frames than a Sample provides");
    }
    maxGrains_ = config.maxGrains;
    grainsPerPartition_ = std::max<std::uint32_t>(1, std::min(config.grainsPerPartition, maxGrains_));
    partitions_ = (maxGrains_ + grainsPerPartition_ - 1) / grainsPerPartition_;
    channels_ = config.outputChannels;
    accChannels_ = channels_ > 2 ? channels_ : 2;
    maxFrames_ = maxFrames;
    interpolation_ = config.interpolation;
    batching_ = config.batchGrains;
    constexpr std::size_t kFloatsPerLine = 16;
    stride_ = ((static_cast<std::size_t>(maxFrames) + kFloatsPerLine - 1) / kFloatsPerLine) * kFloatsPerLine;
    const std::uint64_t floats = static_cast<std::uint64_t>(partitions_) * accChannels_ * stride_;
    if (floats > (std::uint64_t{1} << 28)) {
        release();
        return base::baseError(base::BaseError::Capacity, "Renderer: accumulator storage above 1 GiB");
    }
    accumulators_.assign(static_cast<std::size_t>(floats), 0.0f);
    touched_.assign(partitions_, 0);
    batchCounts_.assign(partitions_, 0u);
    // One table at the default cutoff, the source Nyquist, serves every grain whatever its
    // increment: a grain read faster than 1x is not band-limited here (docs/GRAINS.md §5).
    if (interpolation_ == Interpolation::Sinc8) {
        sincTable_.emplace(nrt, 8);
    } else if (interpolation_ == Interpolation::Sinc16) {
        sincTable_.emplace(nrt, 16);
    }
    buildPanTable();
    return {};
}

void Renderer::reset() noexcept {
    std::fill(accumulators_.begin(), accumulators_.end(), 0.0f);
    std::fill(touched_.begin(), touched_.end(), std::uint8_t{0});
}

void Renderer::release() noexcept {
    std::vector<float>().swap(accumulators_);
    std::vector<std::uint8_t>().swap(touched_);
    std::vector<std::uint32_t>().swap(batchCounts_);
    sincTable_.reset();
    partitions_ = 0;
    grainsPerPartition_ = 0;
    maxGrains_ = 0;
    channels_ = 0;
    accChannels_ = 0;
    maxFrames_ = 0;
    stride_ = 0;
    batching_ = false;
}

void Renderer::buildPanTable() noexcept {
    constexpr std::uint32_t steps = kPanTableSteps;
    for (std::uint32_t i = 0; i <= steps; ++i) {
        const double t = static_cast<double>(i) / static_cast<double>(steps) * (std::numbers::pi * 0.5);
        panTable_[2 * i] = static_cast<float>(std::cos(t));
        panTable_[2 * i + 1] = static_cast<float>(std::sin(t));
    }
    // Exact extremes: hard pan is bit-exact unity in one channel and silence in the other.
    panTable_[0] = 1.0f;
    panTable_[1] = 0.0f;
    panTable_[2 * steps] = 0.0f;
    panTable_[2 * steps + 1] = 1.0f;
    panTable_[2 * steps + 2] = panTable_[2 * steps]; // guard pair for the i + 1 read at pan == +1
    panTable_[2 * steps + 3] = panTable_[2 * steps + 1];
}

void Renderer::panGains(float pan, float& gainLeft, float& gainRight) const noexcept {
    panGainsFromTable(panTable_.data(), pan, gainLeft, gainRight);
}

std::uint32_t Renderer::partitionBegin(std::uint32_t partition) const noexcept {
    return partition < partitions_ ? partition * grainsPerPartition_ : 0;
}

std::uint32_t Renderer::partitionEnd(std::uint32_t partition) const noexcept {
    if (partition >= partitions_) {
        return 0;
    }
    return std::min((partition + 1) * grainsPerPartition_, maxGrains_);
}

template <class Interp>
void Renderer::renderRange(const Interp& interp, GrainPool& pool, std::uint32_t begin, std::uint32_t end,
                           const SourceViews& sources, const dsp::WindowBank& windows, float* accLeft, float* accRight,
                           base::Frames frames, base::SamplePosition segmentStart, std::uint8_t& touched,
                           const rt::TaskSet* job) noexcept {
    const PoolArrays a = arraysOf(pool);
    const float* const panTable = panTable_.data();
    const bool monoOutput = channels_ < 2;

    for (std::uint32_t k = begin; k < end; ++k) {
        if (givenUp(job)) {
            return;
        }
        GrainStart start;
        if (!beginGrain(a, k, sources, windows, frames, segmentStart, monoOutput, start)) {
            continue;
        }
        if (touched == 0u) {
            std::memset(accLeft, 0, static_cast<std::size_t>(frames) * sizeof(float));
            std::memset(accRight, 0, static_cast<std::size_t>(frames) * sizeof(float));
            touched = 1u;
        }
        const SourceView& view = *start.view;
        const dsp::WindowTable& window = *start.window;
        GrainWork& work = start.work;
        const float* const channelLeft = view.channels[0];
        const float* const channelRight = start.stereoRead ? view.channels[1] : nullptr;
        if (view.isRing()) {
            const SourceReader<Interp, true> reader{interp, 0.0, view.mask};
            if (start.stereoRead) {
                renderGrain<SourceReader<Interp, true>, true>(reader, work, window, panTable, channelLeft, channelRight, accLeft + start.start, accRight + start.start, start.toRender);
            } else {
                renderGrain<SourceReader<Interp, true>, false>(reader, work, window, panTable, channelLeft, channelRight, accLeft + start.start, accRight + start.start, start.toRender);
            }
        } else {
            const SourceReader<Interp, false> reader{interp, static_cast<double>(view.length - 1), 0u};
            if (start.stereoRead) {
                renderGrain<SourceReader<Interp, false>, true>(reader, work, window, panTable, channelLeft, channelRight, accLeft + start.start, accRight + start.start, start.toRender);
            } else {
                renderGrain<SourceReader<Interp, false>, false>(reader, work, window, panTable, channelLeft, channelRight, accLeft + start.start, accRight + start.start, start.toRender);
            }
        }
        a.positions[k] = sanitisePosition(work.position);
        a.ages[k] = work.age;
        a.flags[k] = start.dies ? static_cast<std::uint8_t>(start.flags | kGrainDead) : start.flags;
    }
}

// The batched path: a batch is the eight consecutive slots of the partition starting at a
// multiple of eight, live or not; an empty or finished slot is a silent lane that reads a small
// zero source. The grouping is fixed by slot index, so the order in which contributions are
// summed depends on nothing the host decides.
void Renderer::renderRangeBatched(const detail::GrainKernels& kernels, GrainPool& pool, std::uint32_t begin, std::uint32_t end,
                                  const SourceViews& sources, const dsp::WindowBank& windows, float* accLeft, float* accRight,
                                  base::Frames frames, base::SamplePosition segmentStart, std::uint8_t& touched,
                                  std::uint32_t& batches, const rt::TaskSet* job) noexcept {
    constexpr int kLanes = detail::GrainBatch::kLanes;
    constexpr double kRingGate = 2.0 * kMaxPosition; // never reached: a ring lane is never gated
    const PoolArrays a = arraysOf(pool);
    const float* const panTable = panTable_.data();
    const bool monoOutput = channels_ < 2;
    detail::RenderBatchFn lanes = kernels.linear;
    detail::RenderBatchFn sparse = kernels.linearSparse;
    switch (interpolation_) {
    case Interpolation::Linear:
        break;
    case Interpolation::Hermite4:
        lanes = kernels.hermite;
        sparse = kernels.hermiteSparse;
        break;
    case Interpolation::Sinc8:
        lanes = kernels.sinc8;
        sparse = kernels.sinc8Sparse;
        break;
    case Interpolation::Sinc16:
        lanes = kernels.sinc16;
        sparse = kernels.sinc16Sparse;
        break;
    }
    detail::GrainBatch batch;
    batch.sincRows = sincTable_.has_value() ? sincTable_->row(0) : nullptr;
    batch.sincOversample = sincTable_.has_value() ? sincTable_->oversample() : 0;
    GrainStart starts[kLanes];
    for (std::uint32_t base = begin; base < end; base += kLanes) {
        if (givenUp(job)) {
            return;
        }
        // The preamble first: a batch without a live lane costs eight flag reads and nothing else.
        bool live[kLanes];
        int active = 0;
        for (int i = 0; i < kLanes; ++i) {
            const std::uint32_t k = base + static_cast<std::uint32_t>(i);
            live[i] = k < end && beginGrain(a, k, sources, windows, frames, segmentStart, monoOutput, starts[i]);
            active += live[i] ? 1 : 0;
        }
        if (active == 0) {
            continue;
        }
        std::uint8_t flags[kLanes];
        bool dies[kLanes];
        bool anyStereo = false;
        float longest = 0.0f;
        for (int i = 0; i < kLanes; ++i) {
            flags[i] = 0;
            dies[i] = false;
            if (!live[i]) {
                batch.position[i] = kSilentPosition;
                batch.increment[i] = 0.0;
                batch.incrementSpan[i] = 0.0;
                batch.gateLow[i] = kSilentPosition;
                batch.gateHigh[i] = kSilentPosition + 1.0;
                batch.age[i] = 0.0f;
                batch.phaseInc[i] = 0.0f;
                batch.ampBase[i] = 0.0f;
                batch.ampSpan[i] = 0.0f;
                batch.panBase[i] = -1.0f;
                batch.panSpan[i] = 0.0f;
                batch.fadeStep[i] = 0.0f;
                batch.start[i] = 0.0f;
                batch.end[i] = 0.0f;
                batch.mask[i] = -1;
                batch.left[i] = kSilentSource;
                batch.right[i] = kSilentSource;
                batch.windowTable[i] = kSilentSource;
                continue;
            }
            const GrainStart& start = starts[i];
            const GrainWork& work = start.work;
            const SourceView& view = *start.view;
            batch.position[i] = work.position;
            batch.increment[i] = work.increment;
            batch.incrementSpan[i] = work.incrementSpan;
            batch.age[i] = work.age;
            batch.phaseInc[i] = work.phaseInc;
            batch.ampBase[i] = work.ampBase;
            batch.ampSpan[i] = work.ampSpan;
            batch.panBase[i] = work.panBase;
            batch.panSpan[i] = work.panSpan;
            batch.fadeStep[i] = work.fadeStep;
            batch.start[i] = static_cast<float>(start.start);
            batch.end[i] = static_cast<float>(start.start + start.toRender);
            longest = std::max(longest, batch.end[i]);
            batch.windowTable[i] = start.window->data();
            batch.left[i] = view.channels[0];
            batch.right[i] = start.stereoRead ? view.channels[1] : view.channels[0];
            anyStereo = anyStereo || start.stereoRead;
            if (view.isRing()) {
                batch.mask[i] = static_cast<std::int32_t>(view.mask);
                batch.gateLow[i] = -kRingGate;
                batch.gateHigh[i] = kRingGate;
            } else {
                batch.mask[i] = -1;
                batch.gateLow[i] = 0.0;
                batch.gateHigh[i] = static_cast<double>(view.length - 1);
            }
            flags[i] = start.flags;
            dies[i] = start.dies;
        }
        if (touched == 0u) {
            std::memset(accLeft, 0, static_cast<std::size_t>(frames) * sizeof(float));
            std::memset(accRight, 0, static_cast<std::size_t>(frames) * sizeof(float));
            touched = 1u;
        }
        batch.anyStereo = anyStereo ? 1 : 0;
        (active <= kSparseLanes ? sparse : lanes)(batch, panTable, accLeft, accRight, static_cast<std::uint32_t>(longest));
        for (int i = 0; i < kLanes; ++i) {
            if (!live[i]) {
                continue;
            }
            const std::uint32_t k = base + static_cast<std::uint32_t>(i);
            a.positions[k] = sanitisePosition(batch.position[i]);
            a.ages[k] = batch.age[i];
            a.flags[k] = dies[i] ? static_cast<std::uint8_t>(flags[i] | kGrainDead) : flags[i];
        }
        ++batches;
    }
}

void Renderer::renderPartition(GrainPool& pool, std::uint32_t partition, const SourceViews& sources,
                               const dsp::WindowBank& windows, base::Frames frames, base::SamplePosition segmentStart,
                               const rt::TaskSet* job) noexcept {
    if (!isPrepared() || partition >= partitions_) {
        return;
    }
    touched_[partition] = 0u;
    const base::Frames count = std::min(frames, maxFrames_);
    if (count == 0) {
        return;
    }
    const std::uint32_t begin = partitionBegin(partition);
    // Nothing lives at or above the pool's active bound: a partition above it costs one store.
    const std::uint32_t end = std::min({partitionEnd(partition), pool.capacity(), pool.activeBound()});
    if (begin >= end) {
        return;
    }
    float* const accLeft = accumulatorFor(partition, 0);
    float* const accRight = accumulatorFor(partition, 1);
    std::uint8_t& touched = touched_[partition];
    const bool sinc = interpolation_ == Interpolation::Sinc8 || interpolation_ == Interpolation::Sinc16;
    if (batching_ && (!sinc || sincTable_.has_value())) {
        renderRangeBatched(detail::grainKernels(), pool, begin, end, sources, windows, accLeft, accRight, count, segmentStart,
                           touched, batchCounts_[partition], job);
        return;
    }
    switch (interpolation_) {
    case Interpolation::Linear:
        renderRange(dsp::interp::Linear{}, pool, begin, end, sources, windows, accLeft, accRight, count, segmentStart, touched, job);
        break;
    case Interpolation::Hermite4:
        renderRange(dsp::interp::Hermite4{}, pool, begin, end, sources, windows, accLeft, accRight, count, segmentStart, touched, job);
        break;
    case Interpolation::Sinc8:
        if (sincTable_.has_value()) {
            renderRange(dsp::interp::Sinc8{*sincTable_}, pool, begin, end, sources, windows, accLeft, accRight, count, segmentStart,
                        touched, job);
        }
        break;
    case Interpolation::Sinc16:
        if (sincTable_.has_value()) {
            renderRange(dsp::interp::Sinc16{*sincTable_}, pool, begin, end, sources, windows, accLeft, accRight, count, segmentStart,
                        touched, job);
        }
        break;
    }
}

std::uint64_t Renderer::batchesRendered() const noexcept {
    std::uint64_t total = 0;
    for (const std::uint32_t count : batchCounts_) {
        total += count;
    }
    return total;
}

void Renderer::reduceInto(audio::View<float> output, base::Frames frames) noexcept {
    const base::Frames count = std::min(frames, output.numFrames());
    if (count == 0) {
        return;
    }
    const std::uint32_t outputChannelCount = output.numChannels();
    for (std::uint32_t c = 0; c < outputChannelCount; ++c) {
        std::memset(output.channel(c).data(), 0, static_cast<std::size_t>(count) * sizeof(float));
    }
    if (!isPrepared()) {
        return;
    }
    const std::uint32_t rendered = channels_ < 2 ? channels_ : 2;
    const std::uint32_t used = std::min(outputChannelCount, rendered);
    // Fixed reduction order: ascending partition index, whatever ran the partitions.
    for (std::uint32_t partition = 0; partition < partitions_; ++partition) {
        if (touched_[partition] == 0u) {
            continue;
        }
        for (std::uint32_t c = 0; c < used; ++c) {
            float* const destination = output.channel(c).data();
            const float* const source = accumulatorFor(partition, c);
            for (base::Frames f = 0; f < count; ++f) {
                destination[f] += source[f];
            }
        }
    }
}

void Renderer::render(GrainPool& pool, const SourceViews& sources, const dsp::WindowBank& windows, audio::View<float> output,
                      base::Frames frames, base::SamplePosition segmentStart) noexcept {
    base::Frames count = std::min(frames, output.numFrames());
    if (isPrepared()) {
        count = std::min(count, maxFrames_);
        for (std::uint32_t partition = 0; partition < partitions_; ++partition) {
            renderPartition(pool, partition, sources, windows, count, segmentStart);
        }
    }
    reduceInto(output, count);
}

} // namespace keel::grains
