#include <keel/grains/engine.hpp>

#include <keel/base/assert.hpp>

#include <algorithm>
#include <cstring>

namespace keel::grains {
namespace {

/// NaN reads as silence: a broken gain must not multiply audio.
[[nodiscard]] float sanitiseGain(float gain) noexcept {
    if (!(gain == gain)) {
        return 0.0f;
    }
    return std::clamp(gain, -GrainEngine::kMaxOutputGain, GrainEngine::kMaxOutputGain);
}

[[nodiscard]] float clampUnit(float value) noexcept {
    const float low = value > 0.0f ? value : 0.0f;
    return low < 1.0f ? low : 1.0f;
}

[[nodiscard]] std::int64_t floorDiv(base::SamplePosition value, base::SamplePosition period) noexcept {
    return value >= 0 ? value / period : -(((-value) + period - 1) / period);
}

void silence(audio::View<float> view) noexcept {
    for (std::uint32_t c = 0; c < view.numChannels(); ++c) {
        std::memset(view.channel(c).data(), 0, sizeof(float) * view.numFrames());
    }
}

} // namespace

GrainEngine::GrainEngine(const Config& config) : config_(config), effective_(config) {}

GrainEngine::~GrainEngine() { release(); }

base::Status GrainEngine::prepare(const base::NonRealtime& nrt, double sampleRate, base::Frames maxFrames,
                                  base::Frames controlPeriod, std::uint32_t outputChannels) {
    if (tasks_.referenced()) { // a worker may still touch the pool and the views: free nothing under it
        return base::baseError(base::BaseError::Busy, "GrainEngine::prepare: a job of this engine is still running");
    }
    release();
    const base::Status valid = config_.validate();
    if (!valid.ok()) {
        return valid;
    }
    if (!(sampleRate > 0.0) || maxFrames == 0 || controlPeriod == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "GrainEngine: sample rate, maxFrames and control period must be > 0");
    }
    effective_ = config_;
    if (outputChannels > 0 && outputChannels < effective_.outputChannels) {
        effective_.outputChannels = outputChannels;
    }
    if (effective_.outputChannels < 1) {
        effective_.outputChannels = 1;
    }
    base::Status status = pool_.allocate(nrt, effective_.maxGrains);
    if (!status.ok()) {
        release();
        return status;
    }
    status = scheduler_.prepare(nrt, effective_, sampleRate, controlPeriod);
    if (!status.ok()) {
        release();
        return status;
    }
    status = renderer_.prepare(nrt, effective_, maxFrames);
    if (!status.ok()) {
        release();
        return status;
    }
    status = sources_.configure(nrt, effective_.maxSources);
    if (!status.ok()) {
        release();
        return status;
    }
    status = jobSources_.configure(nrt, effective_.maxSources);
    if (!status.ok()) {
        release();
        return status;
    }
    status = tasks_.configure(nrt, renderer_.partitionCount(), {});
    if (!status.ok()) {
        release();
        return status;
    }
    windows_ = std::make_unique<dsp::WindowBank>();
    streamControls_.assign(effective_.maxStreams, StreamControls{});
    const std::uint64_t capacity = std::min<std::uint64_t>(
        static_cast<std::uint64_t>(effective_.maxStreams) * (effective_.maxBirthsPerStreamPerTick + Scheduler::kGateEventSlack),
        kMaxPendingEvents);
    events_.assign(static_cast<std::size_t>(capacity), Event{});
    sampleRate_ = sampleRate;
    maxFrames_ = maxFrames;
    controlPeriod_ = controlPeriod;
    invControlPeriod_ = 1.0f / static_cast<float>(controlPeriod);
    prepared_ = true;
    reset();
    return {};
}

void GrainEngine::reset() noexcept {
    if (lateJob_ && tasks_.busy()) {
        clearOnReclaim_ = true; // the late job still renders into them: they are cleared when it lets go
    } else {
        lateJob_ = false;
        clearOnReclaim_ = false;
        pool_.clear();
        renderer_.reset();
    }
    scheduler_.reset();
    sources_.clear();
    controls_ = Controls{};
    for (StreamControls& lane : streamControls_) {
        lane = StreamControls{};
    }
    eventCount_ = 0;
    droppedEvents_ = 0;
    gainPrev_ = 1.0f;
    gainTarget_ = 1.0f;
    gainStep_ = 0.0f;
    gainEstablished_ = false;
    lastTickIndex_ = 0;
}

void GrainEngine::release() noexcept {
    KEEL_ASSERT(!tasks_.referenced()); // a worker may still touch what this frees: wait for !jobInFlight()
    prepared_ = false;
    pool_.release();
    scheduler_.release();
    renderer_.release();
    sources_.clear();
    jobSources_.clear();
    lateJob_ = false;
    clearOnReclaim_ = false;
    stats_ = Stats{};
    windows_.reset();
    std::vector<StreamControls>().swap(streamControls_);
    std::vector<Event>().swap(events_);
    controls_ = Controls{};
    effective_ = config_;
    eventCount_ = 0;
    droppedEvents_ = 0;
    gainPrev_ = 1.0f;
    gainTarget_ = 1.0f;
    gainStep_ = 0.0f;
    gainEstablished_ = false;
    lastTickIndex_ = 0;
}

void GrainEngine::setStreamControls(std::uint32_t stream, const StreamControls& controls) noexcept {
    if (stream < streamControls_.size()) {
        streamControls_[stream] = controls;
    }
}

const StreamControls& GrainEngine::streamControls(std::uint32_t stream) const noexcept {
    if (stream >= streamControls_.size()) {
        return scheduler_.streamControls(0xFFFFFFFFu); // the scheduler's shared fallback
    }
    return streamControls_[stream];
}

void GrainEngine::triggerGrain(std::uint32_t stream, base::Frames offset) noexcept {
    queueEvent(stream, offset, EventKind::Trigger);
}

void GrainEngine::triggerStreamGate(std::uint32_t stream, bool on, base::Frames offset) noexcept {
    queueEvent(stream, offset, on ? EventKind::GateOn : EventKind::GateOff);
}

void GrainEngine::queueEvent(std::uint32_t stream, base::Frames offset, EventKind kind) noexcept {
    if (stream >= streamControls_.size() || eventCount_ >= events_.size()) {
        if (droppedEvents_ < (1u << 30)) {
            ++droppedEvents_;
        }
        return;
    }
    Event& event = events_[eventCount_];
    event.offset = offset;
    event.stream = stream;
    event.kind = kind;
    ++eventCount_;
}

// --- the block loop ---------------------------------------------------------------------------

void GrainEngine::process(audio::View<float> output, base::SamplePosition position, rt::WorkerSource* workers,
                          rt::Realtime* rt, std::uint64_t budgetNanos) noexcept {
    const base::Frames frames = output.numFrames();
    if (frames == 0) {
        return; // no segments: queued events belong to the next non-empty block
    }
    if (!prepared_ || windows_ == nullptr) {
        for (std::uint32_t c = 0; c < output.numChannels(); ++c) {
            std::memset(output.channel(c).data(), 0, sizeof(float) * frames);
        }
        eventCount_ = 0;
        return;
    }
    workers_ = workers;
    rt_ = rt;
    budgetNanos_ = budgetNanos;
    const auto period = static_cast<base::SamplePosition>(controlPeriod_);
    base::Frames offset = 0;
    while (offset < frames) {
        const base::SamplePosition at = position + static_cast<base::SamplePosition>(offset);
        const std::int64_t tickIndex = floorDiv(at, period);
        const base::SamplePosition cellEnd = (tickIndex + 1) * period;
        const base::Frames toCell = static_cast<base::Frames>(std::min<base::SamplePosition>(cellEnd - at, frames - offset));
        const base::Frames length = std::min<base::Frames>(toCell, maxFrames_);
        Segment segment{at, length, tickIndex};
        if (at == tickIndex * period) {
            latchTick(tickIndex);
        } else if (!gainEstablished_) {
            // A block starting inside a period whose tick this engine never saw: hold the
            // latched gain flat, as processing the whole cell would have.
            gainPrev_ = sanitiseGain(controls_.outputGain);
            gainTarget_ = gainPrev_;
            gainStep_ = 0.0f;
        }
        dispatchEvents(offset, offset + length, frames);
        if (lateJob_ && !reclaim(segment.position)) {
            // A participant of a job that did not complete is still inside it, and the pool is
            // the job's until it leaves: the segment is silent, and the schedules advance over it
            // spawning nothing, so that births resume on the absolute grid (docs/GRAINS.md §5).
            scheduler_.skip(segment);
            silence(output.slice(offset, length));
            ++stats_.heldSegments;
        } else {
            static_cast<void>(scheduler_.harvest(pool_, segment.position));
            scheduler_.tick(segment, controls_, sources_, pool_);
            renderSegment(segment, offset, output);
        }
        offset += length;
    }
    eventCount_ = 0;
    workers_ = nullptr;
    rt_ = nullptr;
}

void GrainEngine::latchTick(std::int64_t tickIndex) noexcept {
    for (std::uint32_t lane = 0; lane < streamControls_.size(); ++lane) {
        scheduler_.setStreamControls(lane, streamControls_[lane]);
    }
    const float target = sanitiseGain(controls_.outputGain);
    if (!gainEstablished_) {
        gainPrev_ = target; // the first tick establishes the gain instead of ramping from nowhere
        gainEstablished_ = true;
    } else {
        gainPrev_ = gainTarget_;
    }
    gainTarget_ = target;
    gainStep_ = (gainTarget_ - gainPrev_) * invControlPeriod_;
    lastTickIndex_ = tickIndex;
}

void GrainEngine::dispatchEvents(base::Frames segmentStart, base::Frames segmentEnd, base::Frames blockFrames) noexcept {
    for (std::uint32_t index = 0; index < eventCount_; ++index) {
        const Event& event = events_[index];
        base::Frames offset = std::min(event.offset, blockFrames - 1);
        if (offset < segmentStart || offset >= segmentEnd) {
            continue;
        }
        const base::Frames inSegment = offset - segmentStart;
        switch (event.kind) {
        case EventKind::Trigger:
            scheduler_.triggerGrain(event.stream, inSegment);
            break;
        case EventKind::GateOn:
            scheduler_.triggerStreamGate(event.stream, true, inSegment);
            break;
        case EventKind::GateOff:
            scheduler_.triggerStreamGate(event.stream, false, inSegment);
            break;
        }
    }
}

/// After a job that did not complete: false while a participant is still inside it. Once the
/// last one has left, the engine takes the pool back - retiring every grain that missed frames,
/// or clearing it for a reset() that came meanwhile - and the segment goes on as any other.
bool GrainEngine::reclaim(base::SamplePosition at) noexcept {
    if (tasks_.busy()) {
        return false;
    }
    lateJob_ = false;
    ++stats_.reclaims;
    if (clearOnReclaim_) {
        clearOnReclaim_ = false;
        pool_.clear();
        renderer_.reset();
    } else {
        stats_.retiredGrains += pool_.harvestMissed(at);
    }
    return true;
}

void GrainEngine::runPartitionTask(void* context, std::uint32_t task, std::uint32_t worker, rt::Realtime& rt) noexcept {
    static_cast<void>(worker);
    static_cast<void>(rt);
    auto* self = static_cast<GrainEngine*>(context);
    self->renderer_.renderPartition(self->pool_, task, self->jobSources_, *self->windows_, self->jobFrames_, self->jobSegmentStart_,
                                    &self->tasks_);
}

void GrainEngine::renderRange(audio::View<float> view, base::Frames frames, base::SamplePosition segmentStart) noexcept {
    if (workers_ != nullptr && rt_ != nullptr && renderer_.partitionCount() > 1) {
        jobFrames_ = frames;
        jobSegmentStart_ = segmentStart;
        // The job reads its own copy: the product sets sources_ for its next block while a late
        // participant may still be reading what this job was given.
        for (std::uint32_t slot = 0; slot < sources_.count(); ++slot) {
            jobSources_.set(slot, sources_.at(slot));
        }
        const rt::Executor::Outcome outcome =
            executor_.run(tasks_, workers_, rt::TaskFunction{&GrainEngine::runPartitionTask, this}, *rt_, budgetNanos_);
        if (outcome == rt::Executor::Outcome::Completed) {
            renderer_.reduceInto(view, frames);
        } else if (outcome == rt::Executor::Outcome::Skipped && !tasks_.hasRunningTasks()) {
            // No task ran and none is running: every segment is held while a job that did not
            // complete is busy, so a skip here is a completed job's participant still on its way
            // out of the set. Nobody holds the pool: the segment renders here and no grain misses it.
            renderer_.render(pool_, sources_, *windows_, view, frames, segmentStart);
        } else {
            silence(view); // the M10 rule: the segment is silent, and the job keeps the pool until it lets go
            lateJob_ = true;
        }
        return;
    }
    renderer_.render(pool_, sources_, *windows_, view, frames, segmentStart);
}

void GrainEngine::renderSegment(const Segment& segment, base::Frames blockOffset, audio::View<float> blockOutput) noexcept {
    const base::Frames length = segment.length;
    if (length == 0) {
        return;
    }
    const base::SamplePosition cellStart = segment.tickIndex * static_cast<base::SamplePosition>(controlPeriod_);
    const auto cellOffset = static_cast<base::Frames>(segment.position - cellStart);
    // Every grain, newborns included, starts at its own frame inside the renderer (its birth
    // frame against segment.position), so the segment renders once.
    audio::View<float> view = blockOutput.slice(blockOffset, length);
    renderRange(view, length, segment.position);
    applyOutputGain(view, cellOffset);
}

void GrainEngine::applyOutputGain(audio::View<float> view, base::Frames cellOffset) const noexcept {
    const base::Frames frames = view.numFrames();
    const float base = gainPrev_;
    const float step = gainStep_;
    for (std::uint32_t channel = 0; channel < view.numChannels(); ++channel) {
        float* const samples = view.channel(channel).data();
        for (base::Frames frame = 0; frame < frames; ++frame) {
            // Recomputed from the absolute offset inside the cell: an accumulated ramp would
            // restart at every segment boundary and depend on the block plan.
            samples[frame] *= base + static_cast<float>(cellOffset + frame) * step;
        }
    }
}

// --- snapshot ---------------------------------------------------------------------------------

void GrainEngine::publishSnapshot() noexcept {
    if (lateJob_) {
        return; // a late job writes the pool until it lets go, and the next segment then retires grains
    }
    GrainSnapshot snapshot;
    snapshot.tickIndex = lastTickIndex_;
    snapshot.activeGrains = pool_.activeCount();
    snapshot.spawnedThisTick = scheduler_.birthsThisTick();
    snapshot.stolenThisTick = scheduler_.stolenThisTick();
    if (prepared_ && windows_ != nullptr) {
        const std::uint32_t active = pool_.activeCount();
        std::uint32_t stride = 1;
        if (active > GrainSnapshot::kMaxGrains) {
            stride = (active + GrainSnapshot::kMaxGrains - 1) / GrainSnapshot::kMaxGrains;
        }
        const double* const positions = pool_.position();
        const float* const ages = pool_.age();
        const float* const phaseIncs = pool_.windowPhaseInc();
        const float* const ampStarts = pool_.ampStart();
        const float* const ampEnds = pool_.ampEnd();
        const float* const panStarts = pool_.panStart();
        const float* const panEnds = pool_.panEnd();
        const std::uint16_t* const windowIndices = pool_.windowIndex();
        const std::uint8_t* const slots = pool_.source();
        const std::uint8_t* const lanes = pool_.stream();
        std::uint32_t seen = 0;
        for (std::uint32_t index = 0; index < pool_.capacity(); ++index) {
            if (!pool_.isActive(static_cast<std::int32_t>(index))) {
                continue;
            }
            const std::uint32_t ordinal = seen++;
            if (ordinal % stride != 0) {
                continue;
            }
            const float phase = clampUnit(ages[index] * phaseIncs[index]);
            const SourceView& view = sources_.at(slots[index]);
            GrainSnapshot::G grain{};
            if (view.length > 1) {
                grain.position01 = clampUnit(static_cast<float>(positions[index] / static_cast<double>(view.length - 1)));
            }
            grain.age01 = phase;
            grain.pan = panStarts[index] + (panEnds[index] - panStarts[index]) * phase;
            const std::uint16_t rawWindow = windowIndices[index];
            const std::uint16_t windowIndex = static_cast<int>(rawWindow) < dsp::WindowBank::IndexCount ? rawWindow : std::uint16_t{0};
            grain.amp = windows_->table(windowIndex).at(phase) * (ampStarts[index] + (ampEnds[index] - ampStarts[index]) * phase);
            grain.stream = lanes[index];
            if (!snapshot.grains.pushBack(grain)) {
                break;
            }
        }
    }
    snapshot_.publish(snapshot);
}

} // namespace keel::grains
