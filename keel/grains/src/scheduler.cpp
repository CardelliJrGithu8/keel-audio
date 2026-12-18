#include <keel/grains/scheduler.hpp>

#include <keel/base/assert.hpp>
#include <keel/dsp/conversions.hpp>
#include <keel/dsp/math.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/dsp/window.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace keel::grains {
namespace {

[[nodiscard]] constexpr std::uint32_t addSaturating(std::uint32_t a, std::uint32_t b) noexcept {
    const std::uint64_t sum = static_cast<std::uint64_t>(a) + b;
    constexpr std::uint64_t kMax = std::numeric_limits<std::uint32_t>::max();
    return static_cast<std::uint32_t>(sum < kMax ? sum : kMax);
}

/// Shortest and longest interval a trigger schedule may use, in frames: an absurd density must
/// not produce a non-finite grid (the birth cap bounds the work), and a density of 1e-300 must
/// not push the grid to infinity.
inline constexpr double kMinIntervalFrames = 1.0e-6;
inline constexpr double kMaxIntervalFrames = 1.0e15;
inline constexpr double kMaxSkipCount = 1.0e15;
/// Longest grain: 2^23 frames (about 175 s at 48 kHz). The pool ages grains in float; past 2^24
/// `age + 1.0f == age` and a grain would never reach its length. An octave of margin.
inline constexpr double kMaxGrainFrames = 8388608.0;

/// p wrapped into [lo, lo + span). Exact for any finite p; a degenerate span returns lo.
[[nodiscard]] double wrapInto(double p, double lo, double span) noexcept {
    if (!(span > 0.0)) {
        return lo;
    }
    const double d = p - lo;
    const double w = d - span * std::floor(d / span);
    if (!(w >= 0.0)) {
        return lo;
    }
    return lo + (w < span ? w : 0.0);
}

/// Approximation of a grain's current window value for StealPolicy::Quietest: 4 p (1 - p) is 0
/// at both ends, 1 at the centre and monotone like every symmetric window, so it orders the
/// candidates the way the real window does without touching the bank. Ties break on sequence.
[[nodiscard]] float windowEstimate(float phase01) noexcept {
    const float p = std::clamp(phase01, 0.0f, 1.0f);
    return 4.0f * p * (1.0f - p);
}

[[nodiscard]] constexpr std::uint32_t toPurpose(RandomPurpose purpose) noexcept {
    return static_cast<std::uint32_t>(purpose);
}

} // namespace

base::Status Scheduler::prepare(const base::NonRealtime& nrt, const Config& config, double sampleRate,
                                base::Frames controlPeriod) {
    static_cast<void>(nrt);
    const base::Status valid = config.validate();
    if (!valid.ok()) {
        return valid;
    }
    if (!(sampleRate > 0.0) || controlPeriod == 0) {
        return base::baseError(base::BaseError::InvalidArgument, "Scheduler: sample rate and control period must be > 0");
    }
    const std::uint64_t scratch = static_cast<std::uint64_t>(config.maxStreams) * config.maxBirthsPerStreamPerTick;
    if (scratch > kMaxBirthScratch) {
        return base::baseError(base::BaseError::Capacity, "Scheduler: maxStreams x maxBirthsPerStreamPerTick above the scratch bound");
    }
    release();
    sampleRate_ = sampleRate;
    controlPeriod_ = controlPeriod;
    numStreams_ = config.maxStreams;
    maxBirths_ = config.maxBirthsPerStreamPerTick;
    maxGrains_ = config.maxGrains;
    eventsPerStream_ = maxBirths_ + kGateEventSlack;
    streams_.assign(numStreams_, StreamState{});
    pending_.assign(static_cast<std::size_t>(numStreams_) * eventsPerStream_, PendingEvent{});
    requests_.assign(static_cast<std::size_t>(numStreams_) * maxBirths_, Request{});
    births_.assign(static_cast<std::size_t>(numStreams_) * maxBirths_, Birth{});
    for (std::uint32_t index = 0; index < numStreams_; ++index) {
        streams_[index].randomId = index;
    }
    prepared_ = true;
    reset();
    return {};
}

void Scheduler::release() noexcept {
    std::vector<StreamState>().swap(streams_);
    std::vector<PendingEvent>().swap(pending_);
    std::vector<Request>().swap(requests_);
    std::vector<Birth>().swap(births_);
    numStreams_ = 0;
    maxBirths_ = 0;
    eventsPerStream_ = 0;
    maxGrains_ = 0;
    prepared_ = false;
    hasCell_ = false;
    cellIndex_ = 0;
    lastBirthCount_ = 0;
    birthsThisTick_ = 0;
    stolenThisTick_ = 0;
    refusedThisTick_ = 0;
    droppedThisTick_ = 0;
}

void Scheduler::reset() noexcept {
    for (StreamState& state : streams_) {
        const std::uint32_t id = state.randomId; // configuration, not state: it survives
        state = StreamState{};
        state.randomId = id;
    }
    hasCell_ = false;
    cellIndex_ = 0;
    lastBirthCount_ = 0;
    birthsThisTick_ = 0;
    stolenThisTick_ = 0;
    refusedThisTick_ = 0;
    droppedThisTick_ = 0;
}

void Scheduler::setStreamControls(std::uint32_t index, const StreamControls& controls) noexcept {
    if (validLane(index)) {
        streams_[index].controls = controls;
    }
}

const StreamControls& Scheduler::streamControls(std::uint32_t index) const noexcept {
    return validLane(index) ? streams_[index].controls : fallbackControls_;
}

void Scheduler::setStreamRandomId(std::uint32_t index, std::uint32_t id) noexcept {
    if (validLane(index)) {
        streams_[index].randomId = id;
    }
}

std::uint32_t Scheduler::streamRandomId(std::uint32_t index) const noexcept {
    return validLane(index) ? streams_[index].randomId : 0u;
}

bool Scheduler::streamGate(std::uint32_t index) const noexcept {
    return validLane(index) && streams_[index].gate;
}

std::uint32_t Scheduler::streamBirthsThisTick(std::uint32_t index) const noexcept {
    return validLane(index) ? streams_[index].birthsInCell : 0u;
}

std::uint64_t Scheduler::streamBirthIndex(std::uint32_t index) const noexcept {
    return validLane(index) ? streams_[index].birthIndex : std::uint64_t{0};
}

base::SamplePosition Scheduler::streamScanOrigin(std::uint32_t index) const noexcept {
    return validLane(index) ? streams_[index].armFrame : base::SamplePosition{0};
}

void Scheduler::setStreamScanOrigin(std::uint32_t index, base::SamplePosition frame) noexcept {
    if (validLane(index)) {
        streams_[index].armFrame = frame;
    }
}

double Scheduler::streamNextBirthFrame(std::uint32_t index) const noexcept {
    return validLane(index) ? streams_[index].nextBase : 0.0;
}

std::span<const Scheduler::Birth> Scheduler::lastBirths() const noexcept {
    return std::span<const Birth>(births_.data(), lastBirthCount_);
}

// --- events -----------------------------------------------------------------------------------

void Scheduler::pushEvent(std::uint32_t index, base::Frames offset, EventKind kind) noexcept {
    if (!validLane(index)) {
        return;
    }
    StreamState& state = streams_[index];
    if (state.pendingCount >= eventsPerStream_) {
        state.eventOverflow = addSaturating(state.eventOverflow, 1); // the queue is a capacity
        return;
    }
    PendingEvent& event = pending_[static_cast<std::size_t>(index) * eventsPerStream_ + state.pendingCount];
    event.offset = offset;
    event.kind = kind;
    ++state.pendingCount;
}

void Scheduler::triggerGrain(std::uint32_t index, base::Frames offset) noexcept {
    pushEvent(index, offset, EventKind::Trigger);
}

void Scheduler::triggerStreamGate(std::uint32_t index, bool on, base::Frames offset) noexcept {
    pushEvent(index, offset, on ? EventKind::GateOn : EventKind::GateOff);
}

void Scheduler::clearPending() noexcept {
    for (StreamState& state : streams_) {
        state.pendingCount = 0;
    }
}

std::uint32_t Scheduler::harvest(GrainPool& pool, base::SamplePosition frame) noexcept {
    // Quantised DOWN to the control grid: a segment start is wherever the host cut, the grid
    // is the same under every block plan, and freeing at the grid frees a subset, never more.
    base::SamplePosition at = frame;
    if (prepared_ && controlPeriod_ > 0) {
        const auto period = static_cast<base::SamplePosition>(controlPeriod_);
        at = frame >= 0 ? (frame / period) * period : -(((-frame) + period - 1) / period) * period;
    }
    return pool.harvestBefore(at);
}

// --- trigger schedule -------------------------------------------------------------------------

double Scheduler::intervalFrames(const StreamState& state) const noexcept {
    float rate = 0.0f;
    switch (state.controls.trigger) {
    case TriggerMode::Density:
        rate = state.controls.density;
        break;
    case TriggerMode::Rate:
        rate = state.controls.rateHz;
        break;
    case TriggerMode::External:
        return 0.0;
    }
    if (!(rate > 0.0f)) {
        return 0.0;
    }
    return std::clamp(sampleRate_ / static_cast<double>(rate), kMinIntervalFrames, kMaxIntervalFrames);
}

double Scheduler::jitterOffset(const StreamState& state, double interval) const noexcept {
    const float amount = std::clamp(state.controls.triggerJitter, 0.0f, 1.0f);
    if (!(amount > 0.0f)) {
        return 0.0;
    }
    const std::uint64_t hash = dsp::Rng::derive(seed_, state.randomId, state.birthIndex, toPurpose(RandomPurpose::TriggerJitter));
    return static_cast<double>(amount) * static_cast<double>(dsp::Rng::unit(hash)) * interval;
}

void Scheduler::skipToCellEnd(StreamState& state, double interval, base::SamplePosition cellEnd) noexcept {
    const double target = static_cast<double>(cellEnd);
    if (!(state.nextBase < target)) {
        return;
    }
    double count = std::ceil((target - state.nextBase) / interval);
    if (!(count >= 1.0)) {
        count = 1.0;
    }
    if (count > kMaxSkipCount) {
        count = kMaxSkipCount;
    }
    state.nextBase += count * interval;
    if (state.nextBase < target) {
        state.nextBase = target;
    }
    state.birthIndex += static_cast<std::uint64_t>(count);
    const double reportable = count < 2.0e9 ? count : 2.0e9;
    droppedThisTick_ = addSaturating(droppedThisTick_, static_cast<std::uint32_t>(reportable));
}

bool Scheduler::requestBirth(std::uint32_t index, base::SamplePosition frame) noexcept {
    StreamState& state = streams_[index];
    if (state.birthsInCell >= maxBirths_ || state.requestCount >= maxBirths_) {
        droppedThisTick_ = addSaturating(droppedThisTick_, 1);
        return false;
    }
    Request& request = requests_[static_cast<std::size_t>(index) * maxBirths_ + state.requestCount];
    request.frame = frame;
    request.sequence = state.birthIndex;
    ++state.requestCount;
    ++state.birthsInCell;
    ++state.birthIndex;
    return true;
}

void Scheduler::generateAuto(std::uint32_t index, base::SamplePosition from, base::SamplePosition to,
                             base::SamplePosition cellEnd) noexcept {
    StreamState& state = streams_[index];
    if (!state.controls.active) {
        state.armed = false; // an inactive lane forgets its schedule
        return;
    }
    if (!state.gate || to <= from) {
        return;
    }
    const double interval = intervalFrames(state);
    if (!(interval > 0.0)) {
        return;
    }
    if (!state.armed) {
        state.armed = true;
        state.armFrame = from;
        state.nextBase = static_cast<double>(from);
    }
    const double limit = static_cast<double>(to);
    for (;;) {
        const double when = state.nextBase + jitterOffset(state, interval);
        if (!(when < limit)) {
            break;
        }
        if (state.birthsInCell >= maxBirths_ || state.requestCount >= maxBirths_) {
            // Budget spent: skip to the END OF THE PERIOD so the drop is block-size invariant.
            skipToCellEnd(state, interval, cellEnd);
            break;
        }
        base::SamplePosition frame = dsp::fastFloor(when);
        if (frame < from) {
            frame = from;
        }
        if (frame >= to) {
            frame = to - 1;
        }
        static_cast<void>(requestBirth(index, frame));
        state.nextBase += interval;
    }
}

void Scheduler::generateStream(std::uint32_t index, base::Frames segmentLength, base::SamplePosition segStart,
                               base::SamplePosition segEnd, base::SamplePosition cellEnd) noexcept {
    StreamState& state = streams_[index];
    const std::uint32_t events = state.pendingCount;
    base::SamplePosition cursor = segStart;
    for (std::uint32_t i = 0; i < events; ++i) {
        const PendingEvent event = pending_[static_cast<std::size_t>(index) * eventsPerStream_ + i];
        base::Frames offset = event.offset;
        if (offset > segmentLength - 1) {
            offset = segmentLength - 1;
        }
        base::SamplePosition at = segStart + static_cast<base::SamplePosition>(offset);
        if (at < cursor) {
            at = cursor; // events arrive in order; a stray one is pinned, never rewound
        }
        generateAuto(index, cursor, at, cellEnd);
        switch (event.kind) {
        case EventKind::Trigger:
            if (state.controls.active && state.gate) {
                static_cast<void>(requestBirth(index, at));
            }
            break;
        case EventKind::GateOn:
            if (!state.gate) {
                state.gate = true;
                state.armed = false; // the schedule is armed exactly at `at`
            }
            break;
        case EventKind::GateOff:
            state.gate = false;
            state.armed = false;
            break;
        }
        cursor = at;
    }
    generateAuto(index, cursor, segEnd, cellEnd);
}

void Scheduler::beginCell(std::int64_t tickIndex) noexcept {
    if (hasCell_ && tickIndex == cellIndex_) {
        return;
    }
    cellIndex_ = tickIndex;
    hasCell_ = true;
    birthsThisTick_ = 0;
    stolenThisTick_ = 0;
    refusedThisTick_ = 0;
    droppedThisTick_ = 0;
    for (StreamState& state : streams_) {
        state.birthsInCell = 0;
    }
}

// --- birth parameters -------------------------------------------------------------------------

bool Scheduler::makeParams(std::uint32_t index, const Request& request, const SourceViews& sources,
                           GrainParams& out) const noexcept {
    const StreamState& state = streams_[index];
    const StreamControls& c = state.controls;
    const SourceView& view = sources.at(c.source);
    if (view.isEmpty() || view.length <= 0) {
        return false; // a grain that cannot be placed is not born
    }
    const std::uint32_t id = state.randomId;
    const std::uint64_t seq = request.sequence;
    const auto hashOf = [&](RandomPurpose purpose) noexcept { return dsp::Rng::derive(seed_, id, seq, toPurpose(purpose)); };
    // A source recorded at another rate is addressed in ITS frames.
    const double rateRatio = (view.sampleRateRatio > 0.0 && view.sampleRateRatio < 1.0e6) ? view.sampleRateRatio : 1.0;
    const double sourceRate = sampleRate_ * rateRatio;
    const double lengthFrames = static_cast<double>(view.length);
    const double maxStart = lengthFrames - 1.0;
    // --- region: empty or inverted means the whole source ---
    double lo = c.regionStart * sourceRate;
    double hi = c.regionEnd * sourceRate;
    if (!(hi > lo)) {
        lo = 0.0;
        hi = maxStart;
    }
    lo = std::clamp(lo, 0.0, maxStart);
    hi = std::clamp(hi, 0.0, maxStart);
    if (!(hi >= lo)) {
        lo = 0.0;
        hi = maxStart;
    }
    const double span = hi - lo;
    // --- position ---
    const double spray = static_cast<double>(c.spray) * sourceRate;
    double position = 0.0;
    switch (c.positionMode) {
    case PositionMode::RandomInRegion:
        position = lo + (span > 0.0 ? static_cast<double>(dsp::Rng::unit(hashOf(RandomPurpose::Position))) * span : 0.0);
        break;
    case PositionMode::Scan: {
        const double elapsed = static_cast<double>(request.frame - state.armFrame) / sampleRate_;
        position = c.position * sourceRate + c.scanSpeed * elapsed * sourceRate;
        if (spray != 0.0) {
            position += spray * static_cast<double>(dsp::Rng::bipolar(hashOf(RandomPurpose::Position)));
        }
        position = wrapInto(position, lo, span);
        break;
    }
    case PositionMode::BehindWriteHead: {
        if (view.isRing()) {
            // `position` seconds behind the head AS IT WAS AT THE BIRTH FRAME: the view's head
            // belongs to the end of the segment the product wrote, so it is rewound by the
            // frames between the birth and that end; a frozen ring's headFrame lies in the past
            // and its head stands (no rewind), which keeps the snapshot where it is.
            const std::int64_t ahead = view.headFrame > request.frame ? view.headFrame - request.frame : 0;
            position = static_cast<double>(view.writeHead - ahead) - c.position * sourceRate;
            if (spray != 0.0) {
                position -= spray * static_cast<double>(dsp::Rng::unit(hashOf(RandomPurpose::Position)));
            }
            break;
        }
        position = c.position * sourceRate;
        if (spray != 0.0) {
            position += spray * static_cast<double>(dsp::Rng::bipolar(hashOf(RandomPurpose::Position)));
        }
        position = std::clamp(position, lo, hi);
        break;
    }
    case PositionMode::Fixed:
    default:
        position = c.position * sourceRate;
        if (spray != 0.0) {
            position += spray * static_cast<double>(dsp::Rng::bipolar(hashOf(RandomPurpose::Position)));
        }
        position = std::clamp(position, lo, hi);
        break;
    }
    if (!(position == position)) {
        return false; // NaN control: not placeable
    }
    // --- size ---
    const double sizeSeconds = static_cast<double>(c.sizeSeconds) *
                               (1.0 + static_cast<double>(c.sizeRandom) * static_cast<double>(dsp::Rng::bipolar(hashOf(RandomPurpose::Size))));
    const double grainFrames = std::clamp(sizeSeconds * sampleRate_, 1.0, kMaxGrainFrames);
    // --- pitch and glide ---
    const float semitones = c.pitchSemitones + c.pitchRandomSemitones * dsp::Rng::bipolar(hashOf(RandomPurpose::Pitch));
    double increment = static_cast<double>(dsp::semitonesToRatio(semitones)) * rateRatio;
    double incrementEnd = static_cast<double>(dsp::semitonesToRatio(semitones + c.pitchGlideSemitones)) * rateRatio;
    // --- direction ---
    const float reverseProbability = std::clamp(c.reverseProbability, 0.0f, 1.0f);
    const bool reverse = reverseProbability > 0.0f && dsp::Rng::unit(hashOf(RandomPurpose::Direction)) < reverseProbability;
    if (reverse) {
        // The grain covers the span a forward grain would have; it starts at the far end.
        position += grainFrames * increment;
        increment = -increment;
        incrementEnd = -incrementEnd;
    }
    if (!view.isRing()) {
        position = std::clamp(position, 0.0, maxStart);
    } else {
        // A ring reads at most up to the head as it stood at the birth: the grain must not run
        // ahead of what was written by then.
        const std::int64_t aheadOfBirth = view.headFrame > request.frame ? view.headFrame - request.frame : 0;
        const double head = static_cast<double>(view.writeHead - aheadOfBirth);
        const double oldest = head - lengthFrames;
        const double end = position + grainFrames * increment;
        const double furthest = std::max(position, end);
        if (furthest > head) {
            position -= furthest - head;
        }
        if (std::min(position, position + grainFrames * increment) < oldest) {
            position = oldest;
        }
    }
    // --- level, pan, window ---
    const float amplitude = c.gain * dsp::dbToGain(c.gainRandomDb * dsp::Rng::bipolar(hashOf(RandomPurpose::Gain)));
    const float pan = std::clamp(c.pan + c.panRandom * dsp::Rng::bipolar(hashOf(RandomPurpose::Pan)), -1.0f, 1.0f);
    const float panEnd = std::clamp(pan + c.panDrift, -1.0f, 1.0f);
    const float shape = std::clamp(c.windowShape + c.windowShapeRandom * dsp::Rng::bipolar(hashOf(RandomPurpose::WindowShape)), 0.0f, 1.0f);
    // The death frame is the frame the RENDERER stops on, from the float length the pool stores:
    // the renderer renders ceil(lengthFrames) frames.
    const float storedLength = static_cast<float>(grainFrames);
    const double renderedFrames = std::ceil(static_cast<double>(storedLength));
    out.position = position;
    out.increment = increment;
    out.incrementEnd = incrementEnd;
    out.lengthFrames = storedLength;
    out.birthFrame = request.frame;
    out.deathFrame = request.frame + static_cast<base::SamplePosition>(renderedFrames);
    out.ampStart = amplitude;
    out.ampEnd = amplitude;
    out.panStart = pan;
    out.panEnd = panEnd;
    out.windowIndex = dsp::WindowBank::index(c.window, shape);
    out.source = static_cast<std::uint8_t>(std::min<std::uint32_t>(c.source, 255));
    out.stream = static_cast<std::uint8_t>(std::min<std::uint32_t>(index, 255));
    out.flags = reverse ? static_cast<std::uint8_t>(kGrainReverse) : std::uint8_t{0};
    out.sourceVersion = view.version;
    return true;
}

// --- stealing ---------------------------------------------------------------------------------

std::int32_t Scheduler::findVictim(const GrainPool& pool, StealPolicy policy, base::SamplePosition frame) noexcept {
    const std::uint32_t capacity = pool.capacity();
    const std::uint8_t* const flags = pool.flags();
    const std::uint64_t* const sequence = pool.sequence();
    if (flags == nullptr || sequence == nullptr) {
        return -1;
    }
    std::int32_t best = -1;
    std::uint64_t bestSequence = 0;
    switch (policy) {
    case StealPolicy::Oldest:
        for (std::uint32_t i = 0; i < capacity; ++i) {
            if ((flags[i] & kGrainActive) == 0u) {
                continue;
            }
            if (best < 0 || sequence[i] < bestSequence) {
                best = static_cast<std::int32_t>(i);
                bestSequence = sequence[i];
            }
        }
        break;
    case StealPolicy::Newest:
        for (std::uint32_t i = 0; i < capacity; ++i) {
            if ((flags[i] & kGrainActive) == 0u) {
                continue;
            }
            if (best < 0 || sequence[i] > bestSequence) {
                best = static_cast<std::int32_t>(i);
                bestSequence = sequence[i];
            }
        }
        break;
    case StealPolicy::Quietest: {
        const float* const lengthFrames = pool.lengthFrames();
        const base::SamplePosition* const birthFrame = pool.birthFrame();
        const float* const ampStart = pool.ampStart();
        const float* const ampEnd = pool.ampEnd();
        float bestLevel = 0.0f;
        for (std::uint32_t i = 0; i < capacity; ++i) {
            if ((flags[i] & kGrainActive) == 0u) {
                continue;
            }
            // The phase comes from the absolute frame of the birth being placed against the
            // grain's own birth frame; the pool's age lags by a segment.
            const auto elapsed = static_cast<float>(frame - birthFrame[i]);
            const float length = lengthFrames[i];
            const float phase = std::clamp(length > 0.0f ? elapsed / length : 1.0f, 0.0f, 1.0f);
            const float amplitude = ampStart[i] + (ampEnd[i] - ampStart[i]) * phase;
            const float magnitude = amplitude < 0.0f ? -amplitude : amplitude;
            const float level = windowEstimate(phase) * magnitude;
            if (best < 0 || level < bestLevel || (level == bestLevel && sequence[i] < bestSequence)) {
                best = static_cast<std::int32_t>(i);
                bestLevel = level;
                bestSequence = sequence[i];
            }
        }
        break;
    }
    case StealPolicy::RefuseNew:
        return -1;
    }
    return best;
}

std::int32_t Scheduler::spawnWithSteal(GrainPool& pool, const GrainParams& params, StealPolicy policy,
                                       std::uint32_t limit, base::SamplePosition frame) noexcept {
    if (limit == 0) {
        refusedThisTick_ = addSaturating(refusedThisTick_, 1);
        return -1;
    }
    if (pool.activeCount() >= limit) {
        if (policy == StealPolicy::RefuseNew) {
            refusedThisTick_ = addSaturating(refusedThisTick_, 1);
            return -1;
        }
        const std::int32_t victim = findVictim(pool, policy, frame);
        if (victim < 0) {
            refusedThisTick_ = addSaturating(refusedThisTick_, 1);
            return -1;
        }
        pool.kill(victim);
        stolenThisTick_ = addSaturating(stolenThisTick_, 1);
    }
    std::int32_t slot = pool.spawn(params);
    if (slot < 0) {
        if (policy == StealPolicy::RefuseNew) {
            refusedThisTick_ = addSaturating(refusedThisTick_, 1);
            return -1;
        }
        const std::int32_t victim = findVictim(pool, policy, frame);
        if (victim < 0) {
            refusedThisTick_ = addSaturating(refusedThisTick_, 1);
            return -1;
        }
        pool.kill(victim);
        stolenThisTick_ = addSaturating(stolenThisTick_, 1);
        slot = pool.spawn(params);
        if (slot < 0) {
            refusedThisTick_ = addSaturating(refusedThisTick_, 1);
            return -1;
        }
    }
    birthsThisTick_ = addSaturating(birthsThisTick_, 1);
    return slot;
}

// --- the per-segment entry point ---------------------------------------------------------------

bool Scheduler::schedule(const Segment& segment) noexcept {
    if (!prepared_ || segment.length == 0) {
        return false;
    }
    beginCell(segment.tickIndex);
    const base::SamplePosition segStart = segment.position;
    const base::SamplePosition segEnd = segStart + static_cast<base::SamplePosition>(segment.length);
    base::SamplePosition cellEnd = (segment.tickIndex + 1) * static_cast<base::SamplePosition>(controlPeriod_);
    if (cellEnd < segEnd) {
        cellEnd = segEnd;
    }
    for (std::uint32_t index = 0; index < numStreams_; ++index) {
        StreamState& state = streams_[index];
        state.requestCount = 0;
        state.cursor = 0;
        refusedThisTick_ = addSaturating(refusedThisTick_, state.eventOverflow);
        state.eventOverflow = 0;
        generateStream(index, segment.length, segStart, segEnd, cellEnd);
    }
    return true;
}

void Scheduler::skip(const Segment& segment) noexcept {
    lastBirthCount_ = 0;
    if (schedule(segment)) {
        for (std::uint32_t index = 0; index < numStreams_; ++index) {
            droppedThisTick_ = addSaturating(droppedThisTick_, streams_[index].requestCount);
        }
    }
    clearPending();
}

void Scheduler::tick(const Segment& segment, const Controls& controls, const SourceViews& sources, GrainPool& pool) noexcept {
    lastBirthCount_ = 0;
    if (!schedule(segment)) {
        clearPending();
        return;
    }
    const base::SamplePosition segStart = segment.position;
    // Spawn in ascending absolute frame order across every lane (ties on the lane index): what
    // makes slot assignment and sequence numbers identical whether a control period arrives as
    // one segment or as several.
    const std::uint32_t poolLimit = std::min(pool.capacity(), maxGrains_);
    const std::uint32_t limit = std::min(controls.maxActiveGrains, poolLimit);
    for (;;) {
        std::int32_t best = -1;
        base::SamplePosition bestFrame = 0;
        for (std::uint32_t index = 0; index < numStreams_; ++index) {
            const StreamState& candidate = streams_[index];
            if (candidate.cursor >= candidate.requestCount) {
                continue;
            }
            const base::SamplePosition frame = requests_[static_cast<std::size_t>(index) * maxBirths_ + candidate.cursor].frame;
            if (best < 0 || frame < bestFrame) {
                best = static_cast<std::int32_t>(index);
                bestFrame = frame;
            }
        }
        if (best < 0) {
            break;
        }
        StreamState& state = streams_[static_cast<std::uint32_t>(best)];
        const Request request = requests_[static_cast<std::size_t>(best) * maxBirths_ + state.cursor];
        ++state.cursor;
        GrainParams params{};
        std::int32_t slot = -1;
        if (makeParams(static_cast<std::uint32_t>(best), request, sources, params)) {
            slot = spawnWithSteal(pool, params, controls.steal, limit, request.frame);
        } else {
            refusedThisTick_ = addSaturating(refusedThisTick_, 1);
        }
        Birth& birth = births_[lastBirthCount_];
        birth.frame = request.frame;
        birth.sequence = request.sequence;
        birth.offset = static_cast<base::Frames>(request.frame - segStart);
        birth.stream = best;
        birth.slot = slot;
        ++lastBirthCount_;
    }
    clearPending();
}

} // namespace keel::grains
