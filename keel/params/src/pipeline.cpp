#include <keel/params/pipeline.hpp>

#include <keel/base/assert.hpp>

#include <cmath>
#include <cstddef>

namespace keel::params {
namespace {

/// floor(a / b) for b > 0, exact for negative a.
[[nodiscard]] constexpr std::int64_t floorDiv(std::int64_t a, std::int64_t b) noexcept {
    std::int64_t quotient = a / b;
    if ((a % b != 0) && (a < 0)) {
        --quotient;
    }
    return quotient;
}

/// Smallest multiple of `interval` that is >= position.
[[nodiscard]] constexpr std::int64_t firstTickAtOrAfter(std::int64_t position, std::int64_t interval) noexcept {
    return floorDiv(position + interval - 1, interval) * interval;
}

/// The smoothing a parameter actually gets: a stepped mapping never glides, and a non-positive
/// time is None by another name.
[[nodiscard]] Smoothing effectiveSmoothing(const Spec& spec) noexcept {
    if (spec.mapping.isStepped()) {
        return Smoothing::None;
    }
    if (!(spec.smoothing.seconds > 0.0f)) {
        return Smoothing::None;
    }
    return spec.smoothing.kind;
}

[[nodiscard]] float legalPlain(const Mapping& mapping, float plain) noexcept {
    return mapping.isStepped() ? mapping.plainOfStep(mapping.stepOfPlain(plain)) : mapping.clampPlain(plain);
}

[[nodiscard]] float slewToward(float value, float target, float step) noexcept {
    const float delta = target - value;
    if (delta > step) {
        return value + step;
    }
    if (delta < -step) {
        return value - step;
    }
    return target;
}

} // namespace

// ---- Construction / lifecycle --------------------------------------------------------------------

Pipeline::Pipeline(ValueStore& store) : store_(&store), count_(store.size()) {}

Pipeline::~Pipeline() = default;

base::Status Pipeline::prepare(const base::NonRealtime& nrt, const PipelineConfig& config) {
    if (!config.isValid()) {
        return base::baseError(base::BaseError::InvalidArgument,
                               "Pipeline::prepare: sample rate, block size, control interval or note slots invalid");
    }
    config_ = config;
    const std::uint32_t n = count_;
    slots_.assign(n, Slot{});
    tickRuns_ = config.maxFrames / config.controlInterval + 2;
    active_.clear();
    active_.reserve(n);
    scratch_.assign(n, 0.0f);
    notes_.assign(config.noteSlots, NoteSlot{});
    noteRuns_.assign(static_cast<std::size_t>(config.noteSlots) * tickRuns_, Run{});
    inbox_.emplace(nrt, n, config.automationCapacity);
    modulation_.emplace(nrt, n);

    lastSequence_ = store_->sequence_.load(std::memory_order_acquire); // before the values, as in reset()
    loads_ = store_->loads_.load(std::memory_order_acquire);
    std::uint32_t runTotal = 0;
    for (std::uint32_t i = 0; i < n; ++i) {
        Slot& slot = slots_[i];
        const Spec& spec = table().at(i);
        slot.mapping = spec.mapping;
        slot.flags = spec.flags;
        slot.kind = effectiveSmoothing(spec);
        // A smoothed parameter's points are targets its smoother reaches over ticks, and a PerNote
        // parameter's notes' lanes change at ticks: both keep the grid (ADR-0007, amended 2026-10-09).
        slot.stepsAtFrame = slot.kind == Smoothing::None && (slot.flags & static_cast<std::uint32_t>(PerNote)) == 0u;
        slot.seconds = spec.smoothing.seconds;
        configureSlot(slot);
        slot.target = store_->values_[i].load(std::memory_order_relaxed);
        slot.hostMod = 0.0f;
        snapSlot(slot);
        // Room for one run per tick and two more, and for the steps of a parameter that takes them:
        // the rest pay nothing for steps they cannot take.
        slot.runBegin = runTotal;
        slot.runCapacity = tickRuns_ + (slot.stepsAtFrame ? kStepsPerBlock : 0u);
        runTotal += slot.runCapacity;
    }
    runs_.assign(runTotal, Run{});
    blockIndex_ = 0;
    blockStart_ = 0;
    frames_ = 0;
    exactRampsApplied_ = false; // the slots were made again, with the summed law: render() takes up what was asked
    prepared_ = true;
    return base::Status::success();
}

void Pipeline::reset() noexcept {
    if (!prepared_) {
        return;
    }
    // A CLAP host resets on the audio thread, so a load may be publishing while this runs. The
    // sequence is read first: a publish that lands during the reads below then leaves it different,
    // and the next render copies the whole set through the seqlock instead of keeping a torn one
    // (the values used to be read first, which could keep one). The load count comes next, and the
    // store publishes it after the values it counts, so it never runs ahead of them (Block::loads).
    lastSequence_ = store_->sequence_.load(std::memory_order_acquire);
    loads_ = store_->loads_.load(std::memory_order_acquire);
    for (std::uint32_t i = 0; i < count_; ++i) {
        Slot& slot = slots_[i];
        slot.target = store_->values_[i].load(std::memory_order_relaxed);
        slot.hostMod = 0.0f;
        slot.notes = 0;
        snapSlot(slot);
    }
    active_.clear();
    inbox_->clear();
    modulation_->clear();
    for (NoteSlot& note : notes_) {
        note.used = false;
    }
    frames_ = 0;
}

// ---- Per-slot helpers ----------------------------------------------------------------------------

void Pipeline::applyRampLaw() noexcept {
    const bool exact = exactRamps_.load(std::memory_order_acquire);
    if (exact == exactRampsApplied_) {
        return;
    }
    const dsp::RampLaw law = exact ? dsp::RampLaw::Exact : dsp::RampLaw::Summed;
    for (Slot& slot : slots_) {
        slot.ramp.setLaw(law);
    }
    exactRampsApplied_ = exact;
}

void Pipeline::configureSlot(Slot& slot) noexcept {
    const auto interval = static_cast<dsp::Frames>(config_.controlInterval);
    slot.exp.configure(slot.seconds, config_.sampleRate, interval);
    slot.ramp.configure(slot.seconds, config_.sampleRate, interval);
    const double ticksForFullRange = static_cast<double>(slot.seconds) * config_.sampleRate / config_.controlInterval;
    slot.slewStep = ticksForFullRange > 0.0 ? static_cast<float>(1.0 / ticksForFullRange) : 1.0f;
}

void Pipeline::snapSlot(Slot& slot) noexcept {
    slot.targetN = slot.mapping.toNormalized(slot.target);
    slot.valueN = slot.targetN;
    slot.predictedN = slot.targetN;
    slot.exp.snap(slot.targetN);
    slot.ramp.snap(slot.targetN);
    slot.slewValue = slot.targetN;
    slot.hasLastTick = false;
    slot.hasPendingValue = false;
    slot.hasPendingHostMod = false;
    slot.constant = finalPlain(slot, slot.targetN, 0.0f, slot.hostMod);
    slot.segFrom = slot.constant;
    slot.segTo = slot.constant;
    slot.lastFinal = slot.constant;
    slot.lastMod = 0.0f;
    slot.runCount = 0;
    slot.cursor = AutomationInbox::kNone;
    slot.active = false;
    slot.touchedThisBlock = false;
    slot.changed = true; // the first block after prepare/reset reports every parameter
}

void Pipeline::setTarget(Slot& slot, float plain) noexcept {
    slot.target = plain;
    const float normalized = slot.mapping.toNormalized(plain);
    if (normalized == slot.targetN) {
        return; // retargeting an unchanged value would restart a linear ramp: block-plan dependence
    }
    slot.targetN = normalized;
    switch (slot.kind) {
    case Smoothing::None:
    case Smoothing::Slew:
        break;
    case Smoothing::Linear:
        slot.ramp.setTarget(normalized);
        break;
    case Smoothing::Exponential:
        slot.exp.setTarget(normalized);
        break;
    }
}

float Pipeline::advance(Slot& slot) noexcept {
    switch (slot.kind) {
    case Smoothing::None:
        return slot.targetN;
    case Smoothing::Linear:
        return slot.ramp.tick();
    case Smoothing::Exponential:
        return slot.exp.tick();
    case Smoothing::Slew:
        slot.slewValue = slewToward(slot.slewValue, slot.targetN, slot.slewStep);
        return slot.slewValue;
    }
    return slot.targetN;
}

float Pipeline::predict(const Slot& slot) const noexcept {
    switch (slot.kind) {
    case Smoothing::None:
        return slot.targetN;
    case Smoothing::Linear: {
        dsp::LinearRamp copy = slot.ramp; // trivially copyable: predicting is ticking a copy
        return copy.tick();
    }
    case Smoothing::Exponential: {
        dsp::ExpSmoother copy = slot.exp;
        return copy.tick();
    }
    case Smoothing::Slew:
        return slewToward(slot.slewValue, slot.targetN, slot.slewStep);
    }
    return slot.targetN;
}

float Pipeline::finalPlain(const Slot& slot, float normalized, float modulation, float hostMod) const noexcept {
    const bool plainModulation = (slot.flags & static_cast<std::uint32_t>(ModulatePlain)) != 0u;
    float plain = 0.0f;
    if (modulation == 0.0f || plainModulation) {
        // At the target the plain value is the authoritative one itself, not its round trip
        // through the normalized domain (which can differ by an ulp of the range).
        plain = (normalized == slot.targetN) ? slot.target : slot.mapping.toPlain(normalized);
        if (plainModulation) {
            plain += modulation;
        }
    } else {
        plain = slot.mapping.toPlain(detail::clamp01(normalized + modulation));
    }
    plain += hostMod;
    return slot.mapping.clampPlain(plain);
}

void Pipeline::activate(std::uint32_t param) noexcept {
    Slot& slot = slots_[param];
    if (!slot.active) {
        slot.active = true;
        active_.push_back(param); // capacity reserved for every parameter: never reallocates
    }
}

void Pipeline::refreshFromStore() noexcept {
    if (!store_->copyValuesIfChanged(scratch_.data(), lastSequence_, loads_)) {
        return;
    }
    for (std::uint32_t i = 0; i < count_; ++i) {
        Slot& slot = slots_[i];
        if (scratch_[i] != slot.target) {
            setTarget(slot, scratch_[i]);
            activate(i);
        }
    }
}

bool Pipeline::applyHostValue(std::uint32_t param, float plain) noexcept {
    Slot& slot = slots_[param];
    if (store_->gestureActiveFromAudio(param)) {
        return false; // Control owns the value during a gesture
    }
    // A VST3 host's echoes of the plug-in's own edits never get here: the adapter recognises them
    // by value and drops them (formats/vst3/src/echo_filter.hpp, ADR-0007's amendment of 2026-09-30).
    const float value = legalPlain(slot.mapping, plain);
    setTarget(slot, value);
    store_->storeFromAudio(param, value);
    return true;
}

void Pipeline::applyPoint(const AutomationPoint& point) noexcept {
    Slot& slot = slots_[point.param];
    if (!point.scope.isGlobal() && (slot.flags & static_cast<std::uint32_t>(PerNote)) != 0u) {
        if (NoteSlot* note = findNoteSlot(point.param, point.scope, true)) {
            if (point.kind == PointKind::Value) {
                note->value = legalPlain(slot.mapping, point.value);
                note->hasValue = true;
            } else {
                note->modulation = point.value;
                note->hasModulation = true;
            }
        }
        slot.touchedThisBlock = true; // the note's lane is evaluated at the parameter's ticks
        return;
    }
    if (point.kind == PointKind::Value) {
        applyHostValue(point.param, point.value);
    } else {
        slot.hostMod = point.value;
    }
    slot.touchedThisBlock = true;
}

void Pipeline::applyPointsUpTo(Slot& slot, std::uint32_t param, Frames frame) noexcept {
    static_cast<void>(param);
    while (slot.cursor != AutomationInbox::kNone) {
        const AutomationPoint& point = inbox_->at(slot.cursor);
        if (point.frame > frame) {
            return;
        }
        applyPoint(point);
        slot.cursor = inbox_->nextOf(slot.cursor);
    }
}

void Pipeline::applyStepsBefore(Slot& slot, Frames limit) noexcept {
    while (slot.cursor != AutomationInbox::kNone && slot.steps < kStepsPerBlock && slot.runCount > 0) {
        const AutomationPoint& point = inbox_->at(slot.cursor);
        if (point.frame >= limit) {
            return;
        }
        applyPoint(point);
        slot.cursor = inbox_->nextOf(slot.cursor);
        // From this frame the lane holds what the next tick will step it to, with the modulation of the
        // tick before - the run it splits holds that tick's modulation too. A point a gesture refused,
        // or one that repeats the value, changes nothing.
        const float stepped = finalPlain(slot, slot.targetN, slot.lastMod, slot.hostMod);
        Run& last = runs_[slot.runBegin + slot.runCount - 1];
        if (last.from == stepped && last.to == stepped) {
            continue;
        }
        if (point.frame <= last.start) {
            last.from = stepped; // a second point on the same frame, or one on the block's first frame
            last.to = stepped;
        } else {
            appendRun(slot, point.frame, config_.controlInterval, stepped, stepped);
            ++slot.steps;
        }
        // A block that ends before the next tick continues this value in the next one.
        slot.segFrom = stepped;
        slot.segTo = stepped;
    }
}

void Pipeline::applyPending(Slot& slot, std::uint32_t param) noexcept {
    if (slot.hasPendingValue) {
        slot.hasPendingValue = false;
        // The lane's half of a point that came after its block's last tick. The store has had the
        // value since that block (finishParamBlock), so what Control has written since is newer:
        // render() looks at the store next, and lands it over this.
        setTarget(slot, slot.pendingValue);
        slot.touchedThisBlock = true;
    }
    if (slot.hasPendingHostMod) {
        slot.hasPendingHostMod = false;
        slot.hostMod = slot.pendingHostMod;
        slot.touchedThisBlock = true;
    }
    if (slot.notes == 0) {
        return;
    }
    for (NoteSlot& note : notes_) {
        if (!note.used || note.param != param) {
            continue;
        }
        if (note.hasPendingValue) {
            note.hasPendingValue = false;
            note.value = note.pendingValue;
            note.hasValue = true;
            slot.touchedThisBlock = true;
        }
        if (note.hasPendingModulation) {
            note.hasPendingModulation = false;
            note.modulation = note.pendingModulation;
            note.hasModulation = true;
            slot.touchedThisBlock = true;
        }
    }
}

void Pipeline::appendRun(Slot& slot, Frames start, Frames length, float from, float to, Frames phase) noexcept {
    KEEL_EXPECT(slot.runCount < slot.runCapacity);
    if (slot.runCount >= slot.runCapacity) {
        return;
    }
    runs_[slot.runBegin + slot.runCount] = Run{start, length < 1 ? Frames{1} : length, from, to, phase};
    ++slot.runCount;
}

std::size_t Pipeline::noteRunBegin(const NoteSlot& note) const noexcept {
    return static_cast<std::size_t>(&note - notes_.data()) * tickRuns_;
}

void Pipeline::appendNoteRun(NoteSlot& note, Frames start, Frames length, float from, float to, Frames phase) noexcept {
    KEEL_EXPECT(note.runCount < tickRuns_);
    if (note.runCount >= tickRuns_) {
        return;
    }
    noteRuns_[noteRunBegin(note) + note.runCount] = Run{start, length < 1 ? Frames{1} : length, from, to, phase};
    ++note.runCount;
}

void Pipeline::beginParamBlock(Slot& slot, std::uint32_t param) noexcept {
    slot.runCount = 0;
    slot.steps = 0;
    slot.changed = false;
    const auto interval = static_cast<std::int64_t>(config_.controlInterval);
    const std::int64_t firstTick = firstTickAtOrAfter(blockStart_, interval);
    const std::int64_t end = blockStart_ + static_cast<std::int64_t>(frames_);
    const Frames firstFrame = firstTick < end ? static_cast<Frames>(firstTick - blockStart_) : frames_;
    const auto phase = static_cast<Frames>(blockStart_ - slot.lastTick);
    // A block that starts on a tick needs nothing here: the tick emits the first run.
    if (firstFrame > 0) {
        if (slot.hasLastTick && slot.lastTick + interval == firstTick) {
            // Inside the run the previous tick began: continue it with its nominal geometry, `phase`
            // frames in, still heading for the value it reaches at the next tick.
            appendRun(slot, 0, static_cast<Frames>(interval), slot.segFrom, slot.segTo, phase);
        } else {
            // Not where the previous tick left off - the parameter was inactive, or the host's
            // positions jumped: hold the lane's last value until the first tick. For an inactive
            // parameter that is its constant; for an active one the constant is stale, and it was
            // held until 2026-09-30. A parameter that steps at a point's frame holds `segTo`, which
            // equals the last value except after a flush stepped it (applyStepsBefore, flush).
            const float hold = slot.stepsAtFrame ? slot.segTo : slot.lastFinal;
            appendRun(slot, 0, firstFrame, hold, hold);
        }
    }
    if (slot.notes == 0) {
        return;
    }
    // The same for each note's lane. A note no tick has evaluated yet still reads the parameter's
    // lane, and its first tick copies what that lane did before it.
    for (NoteSlot& note : notes_) {
        if (!note.used || note.param != param) {
            continue;
        }
        note.runCount = 0;
        if (firstFrame == 0 || !note.hasLastTick) {
            continue;
        }
        if (note.lastTick + interval == firstTick) {
            appendNoteRun(note, 0, static_cast<Frames>(interval), note.segFrom, note.segTo,
                          static_cast<Frames>(blockStart_ - note.lastTick));
        } else {
            appendNoteRun(note, 0, firstFrame, note.lastFinal, note.lastFinal);
        }
    }
}

void Pipeline::evaluateTick(Slot& slot, std::uint32_t param, std::int64_t position, Frames frame) noexcept {
    if (slot.runCount == 0 && frame > 0) {
        appendRun(slot, 0, frame, slot.constant, slot.constant); // activated inside the block
    }
    const float modulation = modulation_->value(param);
    if (modulation != 0.0f) {
        slot.touchedThisBlock = true;
    }
    // Where the lane is at this tick: the end of the run the previous tick began, when this tick
    // follows it; otherwise the lane's last value - the constant of a parameter that was inactive
    // (the two are equal then), or where an active one stopped when the host's positions jumped or
    // repeated. Not `constant`, which is stale while a parameter is active: a run started from it
    // restarted every block in EARTHQUAKE's tests, which render each block at position 256.
    const auto interval = static_cast<std::int64_t>(config_.controlInterval);
    const float laneNow = slot.hasLastTick && slot.lastTick + interval == position ? slot.segTo : slot.lastFinal;
    slot.valueN = advance(slot);
    slot.predictedN = predict(slot); // only to tell when the smoother has settled
    const float stepped = finalPlain(slot, slot.valueN, modulation, slot.hostMod);
    // An unsmoothed parameter lands on the stepped value at the tick and holds it. A smoothed one
    // starts its run where its lane is and reaches the stepped value at the next tick, so a new
    // target, a host point or a modulation change never steps the lane: putting the stepped value
    // AT the tick stepped it by (1 - pole) of every change, 0.142 of it for the 20 ms default
    // (ADR-0007, amended 2026-09-30). Both use only what is held at the tick: block plans still agree.
    if (slot.notes > 0) {
        evaluateNotes(slot, param, position, frame, modulation, laneNow); // before this tick's run
    }
    slot.segFrom = slot.kind == Smoothing::None ? stepped : laneNow;
    slot.segTo = stepped;
    slot.lastMod = modulation;
    slot.lastTick = position;
    slot.hasLastTick = true;
    appendRun(slot, frame, config_.controlInterval, slot.segFrom, slot.segTo);
}

void Pipeline::evaluateNotes(const Slot& slot, std::uint32_t param, std::int64_t position, Frames frame,
                             float modulation, float laneNow) noexcept {
    const auto interval = static_cast<std::int64_t>(config_.controlInterval);
    for (NoteSlot& note : notes_) {
        if (!note.used || note.param != param) {
            continue;
        }
        float noteNow = laneNow;
        if (!note.hasLastTick) {
            // Addressed since the last tick: until now its voice heard the parameter's own lane.
            note.runCount = 0;
            for (std::uint32_t k = 0; k < slot.runCount; ++k) {
                const Run& run = runs_[slot.runBegin + k];
                appendNoteRun(note, run.start, run.length, run.from, run.to, run.phase);
            }
        } else {
            noteNow = note.lastTick + interval == position ? note.segTo : note.lastFinal;
        }
        const float normalized = note.hasValue ? slot.mapping.toNormalized(note.value) : slot.valueN;
        const float hostMod = slot.hostMod + (note.hasModulation ? note.modulation : 0.0f);
        const float stepped = finalPlain(slot, normalized, modulation, hostMod);
        note.segFrom = slot.kind == Smoothing::None ? stepped : noteNow;
        note.segTo = stepped;
        note.lastTick = position;
        note.hasLastTick = true;
        appendNoteRun(note, frame, config_.controlInterval, note.segFrom, note.segTo);
    }
}

void Pipeline::finishParamBlock(Slot& slot, std::uint32_t param) noexcept {
    // Points after the last tick of the block wait for the next block's first tick, a note's too
    // (they applied at once until 2026-09-30, which made a voice's lane depend on the block plan).
    while (slot.cursor != AutomationInbox::kNone) {
        const AutomationPoint& point = inbox_->at(slot.cursor);
        if (!point.scope.isGlobal() && (slot.flags & static_cast<std::uint32_t>(PerNote)) != 0u) {
            if (NoteSlot* note = findNoteSlot(param, point.scope, true)) {
                if (point.kind == PointKind::Value) {
                    note->pendingValue = legalPlain(slot.mapping, point.value);
                    note->hasPendingValue = true;
                } else {
                    note->pendingModulation = point.value;
                    note->hasPendingModulation = true;
                }
            }
        } else if (point.kind == PointKind::Value) {
            // The store takes the value here, in the block the host sent it in; only the lane waits for
            // the next tick. Until 2026-11-13 the store took it at the start of the next render, before
            // that render looked at the store: over an edit or a load Control had made between the two
            // blocks - a newer value - unless a block boundary happened to lie between the point and
            // that edit, in which case the edit won. The block plan chose which of the two the
            // parameter kept (RS-12b; found by the Chaos Engine session). A gesture is asked about
            // here too, in the block the point came in, as it is for a point that lands on a tick.
            if (!store_->gestureActiveFromAudio(param)) {
                slot.pendingValue = legalPlain(slot.mapping, point.value);
                slot.hasPendingValue = true;
                store_->storeFromAudio(param, slot.pendingValue);
            }
        } else {
            slot.pendingHostMod = point.value;
            slot.hasPendingHostMod = true;
        }
        slot.cursor = inbox_->nextOf(slot.cursor);
    }

    const Lane current = lane(param);
    const float endValue = current.last();
    bool flat = true;
    for (std::uint32_t i = 0; i < slot.runCount && flat; ++i) {
        const Run& run = runs_[slot.runBegin + i];
        flat = run.from == run.to && run.from == endValue;
    }
    slot.changed = !flat || endValue != slot.lastFinal;
    slot.lastFinal = endValue;

    // The notes' lanes: where each ended, and whether all of them were flat there with nothing waiting.
    bool notesQuiet = true;
    if (slot.notes > 0) {
        for (NoteSlot& note : notes_) {
            if (!note.used || note.param != param) {
                continue;
            }
            notesQuiet = notesQuiet && !note.hasPendingValue && !note.hasPendingModulation;
            if (note.runCount == 0) {
                continue;
            }
            const std::size_t begin = noteRunBegin(note);
            const float noteEnd = Lane::runs(std::span<const Run>(noteRuns_.data() + begin, note.runCount), frames_).last();
            for (std::uint32_t i = 0; i < note.runCount && notesQuiet; ++i) {
                const Run& run = noteRuns_[begin + i];
                notesQuiet = run.from == run.to && run.from == noteEnd && noteEnd == note.lastFinal;
            }
            note.lastFinal = noteEnd;
        }
    }

    // A parameter goes inactive only after a block in which a tick evaluated it as settled, with no
    // modulation in force: an inactive parameter is not evaluated at ticks, so its value must be
    // provably unable to change until Control, a point or the modulation engine touches it again.
    const bool settled = slot.valueN == slot.targetN && slot.predictedN == slot.targetN;
    const bool quiet = ticksThisBlock_ > 0 && settled && slot.lastMod == 0.0f && !slot.touchedThisBlock &&
                       !slot.hasPendingValue && !slot.hasPendingHostMod && !slot.changed && notesQuiet;
    slot.touchedThisBlock = false;
    if (quiet) {
        slot.active = false;
        slot.constant = endValue;
        slot.runCount = 0; // the lane was flat at endValue: Constant(endValue) is the same lane
        for (NoteSlot& note : notes_) {
            if (note.used && note.param == param) {
                note.runCount = 0; // likewise: Constant(lastFinal)
            }
        }
    }
}

// ---- Rendering -----------------------------------------------------------------------------------

void Pipeline::render(std::int64_t blockStart, Frames frames) noexcept {
    render(blockStart, frames, TickCallback([](const Tick&) noexcept {}));
}

void Pipeline::render(std::int64_t blockStart, Frames frames, TickCallback onTick) noexcept {
    KEEL_EXPECT(prepared_);
    if (!prepared_) {
        return;
    }
    KEEL_EXPECT(frames <= config_.maxFrames);
    if (frames > config_.maxFrames) {
        frames = config_.maxFrames;
    }
    applyRampLaw();
    blockStart_ = blockStart;
    frames_ = frames;
    if (frames == 0) {
        // No audio, only traffic: a zero-frame render is a flush, which the VST3 adapter already
        // calls for a zero-sample process. Clearing the inbox here lost the host's points; the
        // next block would start from values the host had already replaced.
        flush();
        return;
    }
    ++blockIndex_;

    // Traffic that precedes this block: points left over from the previous block, then Control.
    for (std::size_t k = 0; k < active_.size(); ++k) {
        applyPending(slots_[active_[k]], active_[k]);
    }
    refreshFromStore();
    for (const AutomationPoint& point : inbox_->points()) {
        activate(point.param);
    }
    for (std::size_t k = 0; k < active_.size(); ++k) {
        Slot& slot = slots_[active_[k]];
        slot.cursor = inbox_->firstOf(active_[k]);
        beginParamBlock(slot, active_[k]);
    }

    const auto interval = static_cast<std::int64_t>(config_.controlInterval);
    const std::int64_t end = blockStart + static_cast<std::int64_t>(frames);
    ticksThisBlock_ = 0;
    for (std::int64_t tick = firstTickAtOrAfter(blockStart, interval); tick < end; tick += interval) {
        ++ticksThisBlock_;
        const auto frame = static_cast<Frames>(tick - blockStart);
        for (std::size_t k = 0; k < active_.size(); ++k) {
            Slot& slot = slots_[active_[k]];
            if (slot.stepsAtFrame) {
                applyStepsBefore(slot, frame); // an unsmoothed parameter's points between ticks
            }
            applyPointsUpTo(slot, active_[k], frame);
        }
        modulation_->clear();
        onTick(Tick{floorDiv(tick, interval), tick, frame});
        for (const std::uint32_t param : modulation_->touched()) {
            activate(param);
        }
        for (std::size_t k = 0; k < active_.size(); ++k) {
            evaluateTick(slots_[active_[k]], active_[k], tick, frame);
        }
    }

    std::size_t write = 0;
    for (std::size_t k = 0; k < active_.size(); ++k) {
        const std::uint32_t param = active_[k];
        if (slots_[param].stepsAtFrame) {
            applyStepsBefore(slots_[param], frames_); // and after the block's last tick
        }
        finishParamBlock(slots_[param], param);
        if (slots_[param].active) {
            active_[write++] = param;
        }
    }
    active_.resize(write);
    inbox_->clear();
}

void Pipeline::flush() noexcept {
    if (!prepared_) {
        return;
    }
    applyRampLaw();
    // What the previous block held for its next tick (points after its last tick) is older than
    // anything in the inbox, so it lands first. Left for the next render, applyPending would land
    // it over the newer points flushed here, and the host's last value would be lost.
    for (std::size_t k = 0; k < active_.size(); ++k) {
        applyPending(slots_[active_[k]], active_[k]);
    }
    for (const AutomationPoint& point : inbox_->points()) {
        applyPoint(point);
        activate(point.param);
        // A flush happens at a frame between blocks, so a parameter that steps at a point's frame steps
        // here: the next block holds the new value from its first frame, as one cut at this frame by the
        // host would have from the point (ADR-0007, amended 2026-10-09). `lastFinal` stays the last
        // block's, which is what a flush publishes (the amendment of 2026-10-03).
        Slot& slot = slots_[point.param];
        if (slot.stepsAtFrame) {
            const float stepped = finalPlain(slot, slot.targetN, slot.lastMod, slot.hostMod);
            slot.segFrom = stepped;
            slot.segTo = stepped;
        }
    }
    inbox_->clear();
}

// ---- Accessors ------------------------------------------------------------------------------------

Lane Pipeline::lane(std::uint32_t param) const noexcept {
    KEEL_EXPECT(param < count_);
    if (param >= count_ || !prepared_) {
        return Lane::constant(0.0f, frames_);
    }
    const Slot& slot = slots_[param];
    if (slot.runCount == 0) {
        return Lane::constant(slot.constant, frames_);
    }
    return Lane::runs(std::span<const Run>(runs_.data() + slot.runBegin, slot.runCount), frames_);
}

Lane Pipeline::noteLane(std::uint32_t param, const NoteScope& note) const noexcept {
    if (param >= count_ || !prepared_) {
        return Lane::constant(0.0f, frames_);
    }
    for (const NoteSlot& override : notes_) {
        if (!override.used || override.param != param || !override.note.addresses(note)) {
            continue;
        }
        if (!override.hasLastTick) {
            break; // addressed, but no tick has evaluated it yet: the voice still hears the parameter's lane
        }
        if (override.runCount == 0) {
            return Lane::constant(override.lastFinal, frames_); // settled with its parameter
        }
        return Lane::runs(std::span<const Run>(noteRuns_.data() + noteRunBegin(override), override.runCount), frames_);
    }
    return lane(param);
}

void Pipeline::releaseNote(const NoteScope& note) noexcept {
    for (NoteSlot& override : notes_) {
        if (!override.used) {
            continue;
        }
        const bool sameNote = (override.note.noteId >= 0 && override.note.noteId == note.noteId) || override.note == note;
        if (sameNote) {
            override.used = false;
            Slot& slot = slots_[override.param];
            slot.notes -= slot.notes > 0 ? 1u : 0u;
        }
    }
}

Pipeline::NoteSlot* Pipeline::findNoteSlot(std::uint32_t param, const NoteScope& scope, bool allocate) noexcept {
    NoteSlot* free = nullptr;
    for (NoteSlot& slot : notes_) {
        if (slot.used) {
            if (slot.param == param && slot.note == scope) {
                return &slot;
            }
        } else if (free == nullptr) {
            free = &slot;
        }
    }
    if (!allocate || free == nullptr) {
        return nullptr;
    }
    *free = NoteSlot{};
    free->note = scope;
    free->param = param;
    free->used = true;
    ++slots_[param].notes;
    return free;
}

float Pipeline::value(std::uint32_t param) const noexcept {
    return param < count_ && prepared_ ? slots_[param].target : 0.0f;
}

float Pipeline::final(std::uint32_t param) const noexcept {
    return param < count_ && prepared_ ? slots_[param].lastFinal : 0.0f;
}

bool Pipeline::changed(std::uint32_t param) const noexcept {
    return param < count_ && prepared_ && slots_[param].changed;
}

float Pipeline::hostModulation(std::uint32_t param) const noexcept {
    return param < count_ && prepared_ ? slots_[param].hostMod : 0.0f;
}

void Pipeline::publishSnapshot() noexcept {
    if (!prepared_) {
        return;
    }
    // Sized once - the table does not change after prepare() - and written through local pointers, as
    // FixedVector's copy is: a pushBack per value reloads the size after every store under MSVC.
    static_cast<void>(snapshot_.values.resize(count_));
    static_cast<void>(snapshot_.finals.resize(count_));
    float* const values = snapshot_.values.data();
    float* const finals = snapshot_.finals.data();
    for (std::uint32_t i = 0; i < count_; ++i) {
        values[i] = slots_[i].target;
        finals[i] = slots_[i].lastFinal;
    }
    snapshot_.block = blockIndex_;
    store_->publishSnapshot(snapshot_);
}

} // namespace keel::params
