#include <keel/mod/runtime.hpp>

#include <keel/dsp/math.hpp>
#include <keel/dsp/rng.hpp>
#include <keel/params/spec.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace keel::mod {

namespace {

constexpr std::uint32_t kPurposeHold = 0x6D6F6448u; // "modH"
constexpr std::uint32_t kPurposeNote = 0x6D6F644Eu; // "modN"

/// The Mseg level at `time` (the public msegLevel with a continuation); segment `fromSegment` (if
/// any) starts from `fromLevel` instead of its point's level, so a release or a retrigger
/// continues from where the envelope was. The segment curve is msegShape, the editor's too.
[[nodiscard]] float msegLevelAt(const SourceSpec& spec, double time, std::int32_t fromSegment, float fromLevel) noexcept {
    const std::vector<MsegPoint>& p = spec.points;
    const std::size_t n = p.size();
    if (n == 0) {
        return 0.0f;
    }
    if (time >= static_cast<double>(p[n - 1].time)) {
        return p[n - 1].level;
    }
    for (std::size_t i = 0; i + 1 < n; ++i) {
        const double t0 = static_cast<double>(p[i].time);
        const double t1 = static_cast<double>(p[i + 1].time);
        if (time < t1) {
            const float l0 = static_cast<std::int32_t>(i) == fromSegment ? fromLevel : p[i].level;
            const float u = t1 > t0 ? static_cast<float>((time - t0) / (t1 - t0)) : 1.0f;
            return l0 + (p[i + 1].level - l0) * msegShape(u, p[i + 1].bend);
        }
    }
    return p[n - 1].level;
}

[[nodiscard]] float perSampleCoefficient(float ms, double sampleRate) noexcept {
    if (!(ms > 0.0f)) {
        return 1.0f;
    }
    return static_cast<float>(1.0 - std::exp(-1.0 / (static_cast<double>(ms) * 1.0e-3 * sampleRate)));
}

[[nodiscard]] float unitFrom(std::uint64_t bits) noexcept {
    return static_cast<float>(bits >> 40) * 0x1p-24f; // 24 bits: exactly representable, in [0, 1)
}

[[nodiscard]] float noteValueOf(const VoiceSlot& slot, NoteValue value) noexcept {
    switch (value) {
    case NoteValue::Velocity: return slot.velocity;
    case NoteValue::ReleaseVelocity: return slot.releaseVelocity;
    case NoteValue::Key: return std::clamp(slot.key / 127.0f, 0.0f, 1.0f);
    case NoteValue::Pressure: return slot.pressure;
    case NoteValue::Volume: return std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Volume)] * 0.25f, 0.0f, 1.0f);
    case NoteValue::Pan: return std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Pan)], 0.0f, 1.0f);
    case NoteValue::Tuning: return std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Tuning)] / 120.0f, -1.0f, 1.0f);
    case NoteValue::Vibrato: return std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Vibrato)], 0.0f, 1.0f);
    case NoteValue::Expression: return std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Expression)], 0.0f, 1.0f);
    case NoteValue::Brightness: return std::clamp(slot.expression[static_cast<int>(events::ExpressionKind::Brightness)], 0.0f, 1.0f);
    }
    return 0.0f;
}

} // namespace

Runtime::Runtime(const base::NonRealtime& nrt, const RuntimeConfig& config)
    : config_(config), handoff_(nrt, generations_, 8), generationSlot_(generations_.attach()) {
    config_.maxVoices = std::clamp<std::uint32_t>(config.maxVoices, 1, kMaxVoices);
    if (!(config_.sampleRate > 0.0)) {
        config_.sampleRate = 48000.0;
    }
    if (config_.controlInterval == 0) {
        config_.controlInterval = 32;
    }
    stride_ = (config_.maxVoices + 7u) & ~7u; // whole vectors of eight voices
    globalStates_.resize(Matrix::kMaxSources);
    voiceStates_.resize(static_cast<std::size_t>(Matrix::kMaxSources) * stride_);
    anchorCarry_.resize(static_cast<std::size_t>(Matrix::kMaxSources) * (1 + stride_));
    liveCarry_.resize(Matrix::kMaxSources);
    envelopeLanes_.resize(Matrix::kMaxSources);
    globalValues_.assign(Matrix::kMaxSources, 0.0f);
    voiceValues_.assign(static_cast<std::size_t>(Matrix::kMaxSources) * stride_, 0.0f);
    termSmooth_.assign(Matrix::kMaxConnections, 0.0f);
    smoothKeys_.assign(Matrix::kMaxConnections, SmoothKey{});
    smoothKeysNext_.assign(Matrix::kMaxConnections, SmoothKey{});
    smoothCarry_.assign(Matrix::kMaxConnections, 0.0f);
    voiceSums_.assign(static_cast<std::size_t>(Matrix::kMaxConnections) * stride_, 0.0f);
    voiceActive_.assign(stride_, 0.0f);
    sumTerms_.assign(Matrix::kMaxConnections, detail::SumTerm{});
    voiceHasNote_.assign(config_.maxVoices, 0);
    voiceGateTick_.assign(config_.maxVoices, kImmediate);
    voiceReleaseTick_.assign(config_.maxVoices, kImmediate);
    pendingControllers_.assign(kPendingControllers, PendingController{});
    for (std::atomic<float>& macro : macros_) {
        macro.store(0.0f, std::memory_order_relaxed);
    }
    for (float& c : controllers_) {
        c = 0.0f;
    }
    controllers_[kControllerPitchBend] = 0.5f;
    for (SourceState& s : globalStates_) {
        s.envelope.configure(config_.sampleRate, static_cast<dsp::Frames>(config_.controlInterval));
    }
    for (SourceState& s : voiceStates_) {
        s.envelope.configure(config_.sampleRate, static_cast<dsp::Frames>(config_.controlInterval));
    }
    for (dsp::AdsrLanes<kMaxVoices>& lanes : envelopeLanes_) {
        lanes.configure(config_.sampleRate, static_cast<dsp::Frames>(config_.controlInterval));
    }
}

Runtime::~Runtime() {
    generations_.detach(generationSlot_);
}

std::unique_ptr<Plan> Runtime::publish(std::unique_ptr<Plan> plan) noexcept { return handoff_.publish(std::move(plan)); }

std::uint32_t Runtime::reclaim() noexcept { return handoff_.reclaim(); }

void Runtime::setMacro(std::uint32_t index, float value) noexcept KEEL_RT {
    if (index < kMacroCount) {
        macros_[index].store(std::clamp(value, 0.0f, 1.0f), std::memory_order_relaxed);
    }
}

float Runtime::macro(std::uint32_t index) const noexcept {
    return index < kMacroCount ? macros_[index].load(std::memory_order_relaxed) : 0.0f;
}

void Runtime::setTempo(double bpm) noexcept {
    if (bpm > 0.0) {
        tempo_.store(bpm, std::memory_order_relaxed);
    }
}

void Runtime::beginBlock() noexcept {
    generation_ = generations_.advance();
    const Plan* previous = plan_;
    plan_ = handoff_.adopt(generation_ + 1);
    if (plan_ != previous && plan_ != nullptr) {
        adoptSources(*plan_);
        adoptSmoothing(*plan_);
    }
    if (plan_ != nullptr && (plan_ != previous || plan_->revision() != configuredRevision_)) {
        configureStates(*plan_);
    }
}

void Runtime::endBlock() noexcept {
    // Followers take the rest of the block's samples, so the next block starts where this one
    // ended whatever the ticks saw.
    if (plan_ != nullptr) {
        const std::span<const SourceSpec> sources = plan_->sources();
        for (std::uint32_t s = 0; s < sources.size() && s < Matrix::kMaxSources; ++s) {
            if (sources[s].kind == SourceKind::Follower) {
                followerConsume(sources[s], globalStates_[s], feeds_[s], feeds_[s].frames);
            }
            feeds_[s] = FollowerFeed{};
        }
    }
    generations_.finish(generationSlot_, generation_);
}

void Runtime::adoptSources(const Plan& plan) noexcept {
    // At every adoption, not only when the revision moved: a source edited in place through
    // Matrix::source() keeps the matrix's revision. An LFO's phase anchor stays with its source -
    // by identity (Plan::sourceId), not by index, because Matrix::removeSource renumbers every
    // source after the one it removes - so a republished rate continues from the phase it had. A
    // source the adopted plan did not hold, or one whose kind changed, starts from the closed form.
    // Its live LFO settings (setLfoRate and the rest) go with it the same way, except at the first
    // adoption: with no plan before it, a setting made already stays with its index.
    // Bounded: at most kMaxSources² comparisons and kMaxSources × (2 + stride) copies.
    const bool first = adoptedSources_ == 0;
    const std::span<const SourceSpec> sources = plan.sources();
    const auto count = static_cast<std::uint32_t>(std::min<std::size_t>(sources.size(), Matrix::kMaxSources));
    std::uint32_t from[Matrix::kMaxSources] = {}; ///< per new index: the adopted plan's index of its source, or kNone
    bool moves = false;
    for (std::uint32_t s = 0; s < count; ++s) {
        const std::uint32_t id = plan.sourceId(s);
        from[s] = Plan::kNone;
        for (std::uint32_t o = 0; o < adoptedSources_; ++o) {
            if (adoptedIds_[o] == id && adoptedKinds_[o] == sources[s].kind) {
                from[s] = o;
                break;
            }
        }
        moves = moves || (from[s] != Plan::kNone && from[s] != s);
    }
    const std::size_t perSource = 1 + static_cast<std::size_t>(stride_);
    if (moves) { // copied first, so an anchor is never read after another source's was written over it
        for (std::uint32_t o = 0; o < adoptedSources_; ++o) {
            anchorCarry_[o * perSource] = globalStates_[o].anchor;
            liveCarry_[o] = globalStates_[o].live;
            for (std::uint32_t v = 0; v < stride_; ++v) {
                anchorCarry_[o * perSource + 1 + v] = voiceState(o, v).anchor;
            }
        }
    }
    for (std::uint32_t s = 0; s < count; ++s) {
        if (from[s] == s) {
            continue;
        }
        const bool carried = from[s] != Plan::kNone;
        globalStates_[s].anchor = carried ? anchorCarry_[from[s] * perSource] : PhaseAnchor{};
        if (!first) {
            globalStates_[s].live = carried ? liveCarry_[from[s]] : LfoLive{};
        }
        for (std::uint32_t v = 0; v < stride_; ++v) {
            voiceState(s, v).anchor = carried ? anchorCarry_[from[s] * perSource + 1 + v] : PhaseAnchor{};
        }
    }
    for (std::uint32_t s = 0; s < count; ++s) {
        adoptedIds_[s] = plan.sourceId(s);
        adoptedKinds_[s] = sources[s].kind;
    }
    adoptedSources_ = count;
}

void Runtime::adoptSmoothing(const Plan& plan) noexcept {
    // A smoothed global term that survives the adoption - the same source (by identity, Plan::sourceId,
    // and kind) into the same parameter - keeps its smoother's state, so republishing a matrix does
    // not drop the contribution to zero and glide it back; a new one starts from zero. At every
    // adoption of a new plan, not only when the revision moved: an edit in place through
    // Matrix::connection() (MatrixSurface's setEnabled or setSmoothing) keeps the revision and can
    // still change which term sits at which index, and smoothKeys_ must always describe the layout
    // termSmooth_ runs on. Both plans list their global destinations in parameter order, so one walk
    // pairs them; duplicates pair in order. Bounded by kMaxConnections keys; nothing allocates.
    const std::span<const SourceSpec> sources = plan.sources();
    const std::span<const Plan::Term> terms = plan.terms();
    for (std::uint32_t i = 0; i < smoothKeyCount_; ++i) {
        smoothCarry_[i] = smoothKeys_[i].term < termSmooth_.size() ? termSmooth_[smoothKeys_[i].term] : 0.0f;
        smoothKeys_[i].taken = false;
    }
    for (float& smooth : termSmooth_) {
        smooth = 0.0f;
    }
    std::uint32_t smoothed = 0;
    std::uint32_t oldAt = 0;
    for (const Plan::Destination& d : plan.globalDestinations()) {
        while (oldAt < smoothKeyCount_ && smoothKeys_[oldAt].param < d.param) {
            ++oldAt;
        }
        std::uint32_t oldEnd = oldAt;
        while (oldEnd < smoothKeyCount_ && smoothKeys_[oldEnd].param == d.param) {
            ++oldEnd;
        }
        for (std::uint32_t t = d.firstTerm; t < d.firstTerm + d.termCount && t < termSmooth_.size(); ++t) {
            const Plan::Term& term = terms[t];
            if (!(term.smoothCoefficient > 0.0f) || term.source >= sources.size()) {
                continue;
            }
            const std::uint32_t id = plan.sourceId(term.source);
            const SourceKind kind = sources[term.source].kind;
            for (std::uint32_t i = oldAt; i < oldEnd; ++i) {
                SmoothKey& previous = smoothKeys_[i];
                if (!previous.taken && previous.source == id && previous.kind == kind) {
                    previous.taken = true;
                    termSmooth_[t] = smoothCarry_[i];
                    break;
                }
            }
            smoothKeysNext_[smoothed++] = SmoothKey{d.param, id, kind, t, false};
        }
        oldAt = oldEnd;
    }
    smoothKeys_.swap(smoothKeysNext_);
    smoothKeyCount_ = smoothed;
}

void Runtime::configureStates(const Plan& plan) noexcept {
    // States are kept by source index: an edited matrix keeps its envelopes and phases; a
    // source that changed kind starts afresh at its next evaluation.
    const std::span<const SourceSpec> sources = plan.sources();
    for (std::uint32_t s = 0; s < sources.size() && s < Matrix::kMaxSources; ++s) {
        const SourceSpec& spec = sources[s];
        if (spec.kind == SourceKind::Envelope) {
            globalStates_[s].envelope.setTimes(spec.attack, spec.decay, spec.sustain, spec.release);
            envelopeLanes_[s].setTimes(spec.attack, spec.decay, spec.sustain, spec.release);
        } else if (spec.kind == SourceKind::Follower) {
            globalStates_[s].attackK = perSampleCoefficient(spec.followAttackMs, config_.sampleRate);
            globalStates_[s].releaseK = perSampleCoefficient(spec.followReleaseMs, config_.sampleRate);
        }
    }
    // The per-voice destinations' terms, flattened for the sum kernel: a per-voice source's values
    // by voice, a global source's value broadcast, and mod::shape's polarity mapping as a mode.
    const std::span<const Plan::Term> terms = plan.terms();
    for (const Plan::Destination& d : plan.voiceDestinations()) {
        for (std::uint32_t t = d.firstTerm; t < d.firstTerm + d.termCount && t < sumTerms_.size(); ++t) {
            const Plan::Term& term = terms[t];
            const SourceSpec& spec = sources[term.source];
            detail::SumTerm& flat = sumTerms_[t];
            flat.broadcast = spec.scope != Scope::PerVoice;
            flat.values = flat.broadcast ? &globalValues_[term.source] : &voiceValues_[static_cast<std::size_t>(term.source) * stride_];
            const bool bipolar = sourceBipolar(spec);
            flat.mode = term.polarity == Polarity::Unipolar && bipolar ? 1 : (term.polarity == Polarity::Bipolar && !bipolar ? 2 : 0);
            flat.curve = term.curve;
            flat.depth = term.depth;
        }
    }
    configuredRevision_ = plan.revision();
}

void Runtime::reset() noexcept KEEL_RT {
    // Plain loops, no library fills: this is realtime code (docs/REALTIME_SAFETY.md RS-7).
    const auto rest = [](SourceState& state) noexcept {
        state.value = 0.0f;
        state.envelope.reset(); // keeps the times
        state.step = -1;
        state.held = 0.0f;
        state.msegTime = 0.0;
        state.msegLevel = 0.0f;
        state.msegFromLevel = 0.0f;
        state.msegFromSegment = -1;
        state.msegGate = false;
        state.msegActive = false;
        state.detector = 0.0f; // attackK and releaseK are coefficients, kept
        clearAnchor(state);    // a fresh runtime's LFO phase is the closed form
    };
    for (std::size_t i = 0; i < globalStates_.size(); ++i) {
        rest(globalStates_[i]);
    }
    for (std::size_t i = 0; i < voiceStates_.size(); ++i) {
        rest(voiceStates_[i]);
    }
    for (std::size_t s = 0; s < envelopeLanes_.size(); ++s) {
        for (int lane = 0; lane < static_cast<int>(kMaxVoices); ++lane) {
            envelopeLanes_[s].reset(lane);
        }
    }
    for (std::size_t i = 0; i < globalValues_.size(); ++i) {
        globalValues_[i] = 0.0f;
    }
    for (std::size_t i = 0; i < voiceValues_.size(); ++i) {
        voiceValues_[i] = 0.0f;
    }
    for (std::size_t i = 0; i < termSmooth_.size(); ++i) {
        termSmooth_[i] = 0.0f;
    }
    for (std::size_t i = 0; i < voiceSums_.size(); ++i) {
        voiceSums_[i] = 0.0f;
    }
    for (std::size_t i = 0; i < voiceActive_.size(); ++i) {
        voiceActive_[i] = 0.0f;
    }
    for (std::size_t v = 0; v < voiceHasNote_.size(); ++v) {
        voiceHasNote_[v] = 0;
        voiceGateTick_[v] = kImmediate;
        voiceReleaseTick_[v] = kImmediate;
    }
    for (FollowerFeed& feed : feeds_) {
        feed = FollowerFeed{};
    }
    for (float& value : controllers_) {
        value = 0.0f;
    }
    controllers_[kControllerPitchBend] = 0.5f;
    pendingControllerHead_ = 0;
    pendingControllerCount_ = 0;
    heldVoices_ = 0;
    ticks_ = 0;
}

void Runtime::noteOn(std::uint32_t voice, const VoiceSlot& slot) noexcept {
    if (voice >= config_.maxVoices) {
        return;
    }
    if (plan_ != nullptr) {
        const std::span<const SourceSpec> sources = plan_->sources();
        for (std::uint32_t s = 0; s < sources.size() && s < Matrix::kMaxSources; ++s) {
            const SourceSpec& spec = sources[s];
            SourceState& state = voiceState(s, voice);
            switch (spec.kind) {
            case SourceKind::Envelope:
                if (spec.scope == Scope::PerVoice) {
                    voiceGateTick_[voice] = slot.startTick; // gated by tick() at that tick
                } else if (heldVoices_ == 0) {
                    globalStates_[s].envelope.gate(true);
                }
                break;
            case SourceKind::Mseg:
                if (spec.scope == Scope::PerVoice) {
                    voiceGateTick_[voice] = slot.startTick;
                } else if (heldVoices_ == 0) {
                    msegGateOn(spec, globalStates_[s]);
                }
                break;
            case SourceKind::Random:
                if (spec.scope == Scope::PerVoice) {
                    state.held = unitFrom(dsp::Rng::derive(config_.seed + spec.seed, s, slot.sequence, kPurposeNote));
                }
                break;
            case SourceKind::Lfo:
                clearAnchor(state); // a retriggering voice's phase counts from its note's start tick
                break;
            default:
                break;
            }
        }
    }
    voiceHasNote_[voice] = 1;
    voiceReleaseTick_[voice] = kImmediate; // a pending release of the previous note is void
    ++heldVoices_;
}

void Runtime::noteOff(std::uint32_t voice, std::int64_t releaseTick) noexcept {
    if (voice >= config_.maxVoices || voiceHasNote_[voice] == 0) {
        return;
    }
    voiceHasNote_[voice] = 0;
    if (heldVoices_ > 0) {
        --heldVoices_;
    }
    if (plan_ == nullptr) {
        return;
    }
    const std::span<const SourceSpec> sources = plan_->sources();
    for (std::uint32_t s = 0; s < sources.size() && s < Matrix::kMaxSources; ++s) {
        const SourceSpec& spec = sources[s];
        const bool gated = spec.kind == SourceKind::Envelope || spec.kind == SourceKind::Mseg;
        if (!gated) {
            continue;
        }
        if (spec.scope == Scope::PerVoice) {
            if (releaseTick == kImmediate) {
                voiceGateTick_[voice] = kImmediate;
                if (spec.kind == SourceKind::Envelope) {
                    envelopeLanes_[s].gate(static_cast<int>(voice), false);
                } else {
                    msegGateOff(spec, voiceState(s, voice));
                }
            } else {
                voiceReleaseTick_[voice] = releaseTick; // gated off by tick() at that tick, after a pending gate on
            }
        } else if (heldVoices_ == 0) {
            if (spec.kind == SourceKind::Envelope) {
                globalStates_[s].envelope.gate(false);
            } else {
                msegGateOff(spec, globalStates_[s]);
            }
        }
    }
}

void Runtime::setEnvelopeTimes(std::uint32_t source, float attack, float decay, float sustain, float release) noexcept {
    if (source >= Matrix::kMaxSources) {
        return;
    }
    globalStates_[source].envelope.setTimes(attack, decay, sustain, release);
    envelopeLanes_[source].setTimes(attack, decay, sustain, release);
}

void Runtime::setLfoRate(std::uint32_t source, float rateHz) noexcept KEEL_RT {
    if (source >= Matrix::kMaxSources || !(rateHz >= 0.0f)) {
        return; // what Matrix::addSource refuses, NaN included
    }
    LfoLive& live = globalStates_[source].live;
    live.rateHz = rateHz;
    live.rateSet = true;
}

void Runtime::setLfoShape(std::uint32_t source, LfoShape shape) noexcept KEEL_RT {
    if (source >= Matrix::kMaxSources || static_cast<std::uint32_t>(shape) > static_cast<std::uint32_t>(LfoShape::SampleHold)) {
        return;
    }
    LfoLive& live = globalStates_[source].live;
    live.shape = shape;
    live.shapeSet = true;
}

void Runtime::setLfoSync(std::uint32_t source, bool tempoSync, float beats) noexcept KEEL_RT {
    if (source >= Matrix::kMaxSources || !(beats > 0.0f)) {
        return;
    }
    LfoLive& live = globalStates_[source].live;
    live.tempoSync = tempoSync;
    live.beats = beats;
    live.syncSet = true;
}

void Runtime::clearLfo(std::uint32_t source) noexcept KEEL_RT {
    if (source < Matrix::kMaxSources) {
        globalStates_[source].live = LfoLive{};
    }
}

void Runtime::controller(std::uint32_t number, float value, std::int64_t atTick) noexcept {
    if (number >= kControllerCount) {
        return;
    }
    // Recorded before the deferred branch, because a movement is a movement whenever it arrives:
    // what a person did with a knob does not depend on which tick the value is due at.
    if (std::abs(std::clamp(value, 0.0f, 1.0f) - controllers_[number]) > kMovementThreshold) {
        const std::uint64_t previous = moved_.load(std::memory_order_relaxed);
        moved_.store(((previous >> 8) + 1) << 8 | static_cast<std::uint64_t>(number), std::memory_order_relaxed);
    }
    const float clamped = std::clamp(value, 0.0f, 1.0f);
    if (atTick == kImmediate) {
        controllers_[number] = clamped;
        return;
    }
    // Searching from the newest entry, the first one found for this controller in the run due at
    // this same tick is the controller's latest, so replacing its value lands exactly what queuing
    // both would - whatever order the stamps arrive in. When they arrive in tick order (a
    // frame-ordered stream) that run holds at most one entry per controller and the scan is at most
    // kControllerCount comparisons; an out-of-order caller can build a longer run, bounded by
    // kPendingControllers, and the result stays exact.
    for (std::uint32_t i = pendingControllerCount_; i > 0; --i) {
        PendingController& pending = pendingController(i - 1);
        if (pending.tick != atTick) {
            break;
        }
        if (pending.number == number) {
            pending.value = clamped;
            return;
        }
    }
    if (pendingControllerCount_ == kPendingControllers) {
        // Full (RS-13): the oldest change lands now, ahead of its tick but still ahead of every
        // change queued after it, so no controller ends on anything but the last value sent.
        const PendingController& oldest = pendingControllers_[pendingControllerHead_];
        controllers_[oldest.number] = oldest.value;
        pendingControllerHead_ = pendingControllerHead_ + 1 < kPendingControllers ? pendingControllerHead_ + 1 : 0;
        --pendingControllerCount_;
        landedEarly_.store(landedEarly_.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    }
    pendingController(pendingControllerCount_++) = PendingController{atTick, number, clamped};
}

bool Runtime::movedController(std::uint32_t& number, std::uint64_t& sequence) const noexcept {
    const std::uint64_t packed = moved_.load(std::memory_order_relaxed);
    sequence = packed >> 8;
    number = static_cast<std::uint32_t>(packed & 0xffu);
    return sequence != 0;
}

void Runtime::feedFollower(std::uint32_t source, std::span<const float> samples) noexcept {
    if (source >= Matrix::kMaxSources) {
        return;
    }
    feeds_[source] = FollowerFeed{samples.data(), static_cast<std::uint32_t>(samples.size()), 0};
}

void Runtime::msegGateOn(const SourceSpec& spec, SourceState& state) noexcept {
    // A retrigger continues from the current level: the first segment starts there.
    state.msegFromSegment = state.msegActive ? 0 : -1;
    state.msegFromLevel = state.msegLevel;
    if (!state.msegActive) {
        state.msegLevel = spec.points.empty() ? 0.0f : spec.points[0].level;
    }
    state.msegTime = 0.0;
    state.msegGate = true;
    state.msegActive = spec.points.size() >= 2;
}

void Runtime::msegGateOff(const SourceSpec& spec, SourceState& state) noexcept {
    if (!state.msegActive || !state.msegGate) {
        return;
    }
    state.msegGate = false;
    const auto n = static_cast<std::int32_t>(spec.points.size());
    const bool looping = spec.loopStart >= 0 && spec.loopEnd > spec.loopStart && spec.loopEnd < n;
    const std::int32_t from = looping ? spec.loopEnd : (spec.sustainPoint >= 0 && spec.sustainPoint < n ? spec.sustainPoint : -1);
    if (from < 0) {
        return; // a one-shot envelope runs on; the release changes nothing
    }
    // The release runs from the point the envelope held or looped at, from the current level
    // (or from the point's level when the product asked for that).
    state.msegTime = static_cast<double>(spec.points[static_cast<std::size_t>(from)].time);
    state.msegFromSegment = spec.releaseFromLevel ? from : -1;
    state.msegFromLevel = state.msegLevel;
}

float Runtime::msegTick(const SourceSpec& spec, SourceState& state) noexcept {
    if (!state.msegActive) {
        return 0.0f;
    }
    const std::vector<MsegPoint>& p = spec.points;
    const auto n = static_cast<std::int32_t>(p.size());
    if (n < 2) {
        state.msegActive = false;
        return 0.0f;
    }
    // Like the ADSR, a tick advances first: the first tick after the gate is the first step.
    const double dt = static_cast<double>(config_.controlInterval) / config_.sampleRate;
    double time = state.msegTime + dt;
    if (state.msegGate) {
        const bool looping = spec.loopStart >= 0 && spec.loopEnd > spec.loopStart && spec.loopEnd < n;
        if (looping) {
            const double start = static_cast<double>(p[static_cast<std::size_t>(spec.loopStart)].time);
            const double end = static_cast<double>(p[static_cast<std::size_t>(spec.loopEnd)].time);
            if (time >= end) {
                time = end > start ? start + std::fmod(time - start, end - start) : start;
                state.msegFromSegment = -1; // the loop's own levels from here
            }
        } else if (spec.sustainPoint >= 0 && spec.sustainPoint < n && time >= static_cast<double>(p[static_cast<std::size_t>(spec.sustainPoint)].time)) {
            time = static_cast<double>(p[static_cast<std::size_t>(spec.sustainPoint)].time);
            state.msegFromSegment = -1;
        }
    }
    const float level = msegLevelAt(spec, time, state.msegFromSegment, state.msegFromLevel);
    state.msegLevel = level;
    state.msegTime = time;
    if (!state.msegGate && time >= static_cast<double>(p[static_cast<std::size_t>(n - 1)].time)) {
        state.msegActive = false; // the release reached the last point
    }
    return level;
}

void Runtime::followerConsume(const SourceSpec& spec, SourceState& state, FollowerFeed& feed, std::uint32_t upTo) noexcept {
    upTo = std::min(upTo, feed.frames);
    if (feed.samples == nullptr || upTo <= feed.consumed) {
        return;
    }
    const bool rms = spec.followerMode == FollowerMode::Rms;
    float detector = state.detector;
    // A sample that is not finite counts as silence, and a magnitude above 1e6 as 1e6, as in
    // dsp::LevelDetector::power. Until 2026-11-12 one NaN made the detector NaN for good -
    // (x - NaN) * k is NaN whatever x comes after - an infinity did the same one sample later, and
    // in Rms mode so did a finite sample whose square overflows. The follower's value was then not
    // a number, the pipeline read that as the bottom of the range, and every parameter the
    // follower feeds sat at its minimum until reset(): one bad sample from an uninitialised
    // sidechain buffer, for the rest of the activation (found by reading, in the review's second
    // pass). Every finite sample up to the bound gives the bits it always gave.
    constexpr float kInputLimit = 1.0e6f;
    for (std::uint32_t i = feed.consumed; i < upTo; ++i) {
        const float magnitude = std::fabs(feed.samples[i]);
        const float s = magnitude <= kInputLimit ? magnitude : (magnitude <= std::numeric_limits<float>::max() ? kInputLimit : 0.0f);
        const float x = rms ? s * s : s;
        detector += (x - detector) * (x > detector ? state.attackK : state.releaseK);
    }
    state.detector = detector;
    feed.consumed = upTo;
}

float Runtime::followerValue(const SourceSpec& spec, const SourceState& state) const noexcept {
    const float amplitude = spec.followerMode == FollowerMode::Rms ? std::sqrt(std::max(state.detector, 0.0f)) : state.detector;
    if (spec.followFloorDb < 0.0f) {
        const float db = 20.0f * std::log10(std::max(amplitude, 1.0e-7f));
        return std::clamp((db - spec.followFloorDb) / -spec.followFloorDb, 0.0f, 1.0f);
    }
    return std::clamp(amplitude, 0.0f, 1.0f);
}

float Runtime::mathValue(const SourceSpec& spec, std::uint32_t voice, bool perVoice) const noexcept {
    const auto operand = [&](std::uint32_t index) noexcept -> float {
        if (plan_ == nullptr || index >= Matrix::kMaxSources || index >= plan_->sources().size()) {
            return 0.0f;
        }
        const SourceSpec& o = plan_->sources()[index];
        if (o.scope == Scope::PerVoice) {
            return perVoice ? voiceValues_[static_cast<std::size_t>(index) * stride_ + voice] : 0.0f;
        }
        return globalValues_[index];
    };
    const float a = operand(spec.operandA);
    const float b = operand(spec.operandB);
    float v = 0.0f;
    switch (spec.op) {
    case MathOp::Add: v = a + b; break;
    case MathOp::Subtract: v = a - b; break;
    case MathOp::Multiply: v = a * b; break;
    case MathOp::Min: v = std::min(a, b); break;
    case MathOp::Max: v = std::max(a, b); break;
    case MathOp::Difference: v = std::fabs(a - b); break;
    case MathOp::Average: v = 0.5f * (a + b); break;
    case MathOp::Invert: v = spec.bipolarResult ? -a : 1.0f - a; break;
    }
    return spec.bipolarResult ? std::clamp(v, -1.0f, 1.0f) : std::clamp(v, 0.0f, 1.0f);
}

float Runtime::lfoValue(const SourceSpec& spec, LfoShape shape, std::uint32_t source, double cycles) const noexcept {
    const double turns = cycles + static_cast<double>(spec.phase);
    const auto phase = static_cast<float>(turns - std::floor(turns));
    switch (shape) {
    case LfoShape::Sine: return dsp::fastSin(phase);
    case LfoShape::Triangle: return 1.0f - 4.0f * std::fabs(phase - 0.5f);
    case LfoShape::Saw: return 2.0f * phase - 1.0f;
    case LfoShape::Square: return phase < 0.5f ? 1.0f : -1.0f;
    case LfoShape::SampleHold: {
        const auto step = static_cast<std::uint64_t>(std::floor(turns) + 4.0e9); // offset keeps the sequence non-negative
        return unitFrom(dsp::Rng::derive(config_.seed + spec.seed, source, step, kPurposeHold)) * 2.0f - 1.0f;
    }
    }
    return 0.0f;
}

double Runtime::anchoredCycles(SourceState& state, std::int64_t at, bool inTicks, double rate) const noexcept {
    // Written so that an anchor still at 0 with 0 cycles gives the closed form bit for bit.
    const auto seconds = [&](std::int64_t from) noexcept {
        return inTicks ? static_cast<double>(at - from) * static_cast<double>(config_.controlInterval) / config_.sampleRate
                       : static_cast<double>(at - from) / config_.sampleRate;
    };
    PhaseAnchor& anchor = state.anchor;
    if (!anchor.set) {
        anchor.set = true; // position 0, 0 cycles: the first tick's rate from the start
        anchor.rate = rate;
    } else if (rate != anchor.rate) {
        // Unwrapped, so a sample-and-hold keeps its step sequence across the change.
        anchor.cycles += seconds(anchor.position) * anchor.rate;
        anchor.position = at;
        anchor.rate = rate;
    }
    return anchor.cycles + seconds(anchor.position) * rate;
}

float Runtime::evaluateGlobal(const SourceSpec& spec, std::uint32_t source, SourceState& state, const params::Tick& tick) noexcept {
    const double seconds = static_cast<double>(tick.position) / config_.sampleRate;
    switch (spec.kind) {
    case SourceKind::Lfo: {
        const LfoNow now = lfoNow(spec, state.live);
        if (now.tempoSync) {
            // Tempo sync keeps the closed form until the tempo reaches the runtime tick-stamped: the
            // products set it per block, and an anchor would keep that block-plan dependence for good
            // (docs/MODULATION.md §2).
            clearAnchor(state);
            state.value = lfoValue(spec, now.shape, source, seconds * (tempoAtTick_ / 60.0 / now.beats));
        } else {
            state.value = lfoValue(spec, now.shape, source, anchoredCycles(state, tick.position, false, now.rateHz));
        }
        break;
    }
    case SourceKind::Envelope:
        state.value = state.envelope.tick();
        break;
    case SourceKind::Random: {
        const auto step = static_cast<std::int64_t>(std::floor(seconds * static_cast<double>(spec.rateHz)));
        if (step != state.step) {
            state.step = step;
            state.held = unitFrom(dsp::Rng::derive(config_.seed + spec.seed, source, static_cast<std::uint64_t>(step + 4000000000ll), kPurposeHold));
        }
        state.value = state.held;
        break;
    }
    case SourceKind::Macro:
        state.value = macros_[spec.macro < kMacroCount ? spec.macro : 0].load(std::memory_order_relaxed);
        break;
    case SourceKind::Controller:
        state.value = controllers_[spec.controller < kControllerCount ? spec.controller : 0];
        break;
    case SourceKind::NoteValue:
        state.value = 0.0f; // per voice only
        break;
    case SourceKind::Mseg:
        state.value = msegTick(spec, state);
        break;
    case SourceKind::Follower:
        followerConsume(spec, state, feeds_[source], tick.frame);
        state.value = followerValue(spec, state);
        break;
    case SourceKind::Math:
        state.value = mathValue(spec, 0, false);
        break;
    }
    return state.value;
}

float Runtime::evaluateVoice(const SourceSpec& spec, std::uint32_t source, SourceState& state, const params::Tick& tick, const VoiceSlot& slot,
                             std::uint32_t voice, double sharedCycles) noexcept {
    switch (spec.kind) {
    case SourceKind::Envelope:
        state.value = envelopeLanes_[source].tick(static_cast<int>(voice));
        break;
    case SourceKind::Lfo: {
        const LfoNow now = lfoNow(spec, globalStates_[source].live); // a per-voice source's settings live in its global state
        double cycles = sharedCycles; // hertz, no retrigger: the source's one anchor, advanced in tick()
        if (now.tempoSync) {
            clearAnchor(state);
            const double rate = tempoAtTick_ / 60.0 / now.beats;
            const double seconds = spec.retrigger
                                       ? static_cast<double>(tick.index - slot.startTick) * static_cast<double>(config_.controlInterval) / config_.sampleRate
                                       : static_cast<double>(tick.position) / config_.sampleRate;
            cycles = seconds * rate;
        } else if (spec.retrigger) {
            cycles = anchoredCycles(state, tick.index - slot.startTick, true, now.rateHz);
        }
        state.value = lfoValue(spec, now.shape, source, cycles);
        break;
    }
    case SourceKind::Random:
        state.value = state.held;
        break;
    case SourceKind::NoteValue:
        state.value = noteValueOf(slot, spec.noteValue);
        break;
    case SourceKind::Mseg:
        state.value = msegTick(spec, state);
        break;
    case SourceKind::Math:
        state.value = mathValue(spec, voice, true);
        break;
    case SourceKind::Macro:
    case SourceKind::Controller:
    case SourceKind::Follower:
        state.value = 0.0f; // global only
        break;
    }
    return state.value;
}

void Runtime::tick(const params::Tick& tick, params::ModulationInput& out, std::span<const VoiceSlot> voices) noexcept {
    ++ticks_;
    // Pending controller changes whose tick has come, in arrival order; the rest wait, compacted
    // toward the head. Before the plan check: a tick lands what is due whether or not a plan has
    // been adopted yet, which is what bounds the queue (kPendingControllers).
    std::uint32_t kept = 0;
    for (std::uint32_t i = 0; i < pendingControllerCount_; ++i) {
        const PendingController pending = pendingController(i);
        if (tick.index >= pending.tick) {
            controllers_[pending.number] = pending.value;
        } else {
            pendingController(kept++) = pending;
        }
    }
    pendingControllerCount_ = kept;
    if (plan_ == nullptr) {
        return;
    }
    tempoAtTick_ = tempo_.load(std::memory_order_relaxed);
    const Plan& plan = *plan_;
    const std::span<const SourceSpec> sources = plan.sources();
    const std::uint32_t sourceCount = static_cast<std::uint32_t>(std::min<std::size_t>(sources.size(), Matrix::kMaxSources));
    const std::uint32_t voiceCount = static_cast<std::uint32_t>(std::min<std::size_t>(voices.size(), config_.maxVoices));

    for (std::uint32_t v = 0; v < stride_; ++v) {
        voiceActive_[v] = v < voiceCount && voices[v].active ? 1.0f : 0.0f;
    }
    // Pending note-on gates whose tick has come, then pending releases (a note shorter than a
    // block gates on and off at its own ticks).
    for (std::uint32_t v = 0; v < voiceCount; ++v) {
        if (voiceGateTick_[v] != kImmediate && tick.index >= voiceGateTick_[v]) {
            voiceGateTick_[v] = kImmediate;
            for (std::uint32_t s = 0; s < sourceCount; ++s) {
                if (sources[s].scope != Scope::PerVoice) {
                    continue;
                }
                if (sources[s].kind == SourceKind::Envelope) {
                    envelopeLanes_[s].gate(static_cast<int>(v), true);
                } else if (sources[s].kind == SourceKind::Mseg) {
                    msegGateOn(sources[s], voiceState(s, v));
                }
            }
        }
        if (voiceReleaseTick_[v] != kImmediate && tick.index >= voiceReleaseTick_[v]) {
            voiceReleaseTick_[v] = kImmediate;
            voiceGateTick_[v] = kImmediate;
            for (std::uint32_t s = 0; s < sourceCount; ++s) {
                if (sources[s].scope != Scope::PerVoice) {
                    continue;
                }
                if (sources[s].kind == SourceKind::Envelope) {
                    envelopeLanes_[s].gate(static_cast<int>(v), false);
                } else if (sources[s].kind == SourceKind::Mseg) {
                    msegGateOff(sources[s], voiceState(s, v));
                }
            }
        }
    }
    // Sources: global values once, per-voice values for sounding voices. A per-voice envelope
    // source ticks as lanes (every voice, so a release tail finishes over an idle slot).
    for (std::uint32_t s = 0; s < sourceCount; ++s) {
        const SourceSpec& spec = sources[s];
        if (spec.scope == Scope::Global) {
            globalValues_[s] = evaluateGlobal(spec, s, globalStates_[s], tick);
        } else if (spec.kind == SourceKind::Envelope && batching_) {
            kernels_->envelopeTick(envelopeLanes_[s], voiceCount, &voiceValues_[static_cast<std::size_t>(s) * stride_]);
        } else {
            // A per-voice LFO in hertz without retrigger follows one phase for the source, whatever
            // its voices do: its anchor (kept in the source's global state, which evaluateGlobal
            // never touches for a per-voice source) advances here, once per tick, before the voices.
            double sharedCycles = 0.0;
            if (spec.kind == SourceKind::Lfo && !spec.retrigger) {
                const LfoNow now = lfoNow(spec, globalStates_[s].live);
                if (now.tempoSync) {
                    clearAnchor(globalStates_[s]);
                } else {
                    sharedCycles = anchoredCycles(globalStates_[s], tick.position, false, now.rateHz);
                }
            }
            for (std::uint32_t v = 0; v < voiceCount; ++v) {
                if (!voices[v].active) {
                    // Idle voices still tick their envelopes so a release tail finishes.
                    SourceState& state = voiceState(s, v);
                    if (spec.kind == SourceKind::Envelope) {
                        state.value = envelopeLanes_[s].tick(static_cast<int>(v));
                    } else if (spec.kind == SourceKind::Mseg && state.msegActive) {
                        state.value = msegTick(spec, state);
                    } else if (spec.kind == SourceKind::Math) {
                        state.value = mathValue(spec, v, true); // over the release tails
                    } else {
                        state.value = 0.0f;
                    }
                    voiceValues_[static_cast<std::size_t>(s) * stride_ + v] = state.value;
                    continue;
                }
                voiceValues_[static_cast<std::size_t>(s) * stride_ + v] = evaluateVoice(spec, s, voiceState(s, v), tick, voices[v], v, sharedCycles);
            }
        }
    }

    // Global destinations into the pipeline's modulation input.
    const std::span<const Plan::Term> terms = plan.terms();
    for (const Plan::Destination& d : plan.globalDestinations()) {
        float sum = 0.0f;
        for (std::uint32_t t = d.firstTerm; t < d.firstTerm + d.termCount; ++t) {
            const Plan::Term& term = terms[t];
            const SourceSpec& spec = sources[term.source];
            float contribution = shape(globalValues_[term.source], sourceBipolar(spec), term.polarity, term.curve, term.depth);
            if (term.smoothCoefficient > 0.0f) {
                float& state = termSmooth_[t];
                state = contribution + term.smoothCoefficient * (state - contribution);
                contribution = state;
            }
            sum += contribution;
        }
        out.add(d.param, sum);
    }

    // Per-voice destinations.
    if (batching_) {
        batchedVoiceSums(plan, voiceCount);
    } else {
        scalarVoiceSums(plan, voices, voiceCount);
    }
}

void Runtime::scalarVoiceSums(const Plan& plan, std::span<const VoiceSlot> voices, std::uint32_t voiceCount) noexcept {
    const std::span<const SourceSpec> sources = plan.sources();
    const std::span<const Plan::Term> terms = plan.terms();
    const std::span<const Plan::Destination> voiceDestinations = plan.voiceDestinations();
    for (std::uint32_t di = 0; di < voiceDestinations.size(); ++di) {
        const Plan::Destination& d = voiceDestinations[di];
        for (std::uint32_t v = 0; v < voiceCount; ++v) {
            float sum = 0.0f;
            if (voices[v].active) {
                for (std::uint32_t t = d.firstTerm; t < d.firstTerm + d.termCount; ++t) {
                    const Plan::Term& term = terms[t];
                    const SourceSpec& spec = sources[term.source];
                    const float value = spec.scope == Scope::PerVoice ? voiceValues_[static_cast<std::size_t>(term.source) * stride_ + v]
                                                                      : globalValues_[term.source];
                    sum += shape(value, sourceBipolar(spec), term.polarity, term.curve, term.depth);
                }
            }
            voiceSums_[static_cast<std::size_t>(di) * stride_ + v] = sum;
        }
    }
}

void Runtime::batchedVoiceSums(const Plan& plan, std::uint32_t voiceCount) noexcept {
    // The terms were flattened at adoption; the kernel sums each destination for eight voices
    // at a time, term by term in the scalar order, and zeroes the voices that do not sound.
    const std::span<const Plan::Destination> voiceDestinations = plan.voiceDestinations();
    for (std::uint32_t di = 0; di < voiceDestinations.size(); ++di) {
        const Plan::Destination& d = voiceDestinations[di];
        if (d.firstTerm + d.termCount > sumTerms_.size()) {
            continue;
        }
        kernels_->sumTerms(&sumTerms_[d.firstTerm], d.termCount, voiceActive_.data(), voiceCount, &voiceSums_[static_cast<std::size_t>(di) * stride_]);
    }
}

float Runtime::voiceModulation(std::uint32_t param, std::uint32_t voice) const noexcept {
    if (plan_ == nullptr || voice >= config_.maxVoices) {
        return 0.0f;
    }
    const std::uint32_t destination = plan_->voiceDestinationOf(param);
    if (destination == Plan::kNone) {
        return 0.0f;
    }
    return voiceSums_[static_cast<std::size_t>(destination) * stride_ + voice];
}

float Runtime::applyVoice(const params::Spec& spec, std::uint32_t param, std::uint32_t voice, float plain) const noexcept {
    return applyModulation(spec, plain, voiceModulation(param, voice));
}

float Runtime::applyModulation(const params::Spec& spec, float plain, float modulation) noexcept {
    if (modulation == 0.0f) {
        return plain;
    }
    if (params::hasFlag(spec, params::ModulatePlain)) {
        const float lo = std::min(spec.mapping.min, spec.mapping.max);
        const float hi = std::max(spec.mapping.min, spec.mapping.max);
        return std::clamp(plain + modulation, lo, hi);
    }
    const float normalized = std::clamp(spec.mapping.toNormalized(plain) + modulation, 0.0f, 1.0f);
    return spec.mapping.toPlain(normalized);
}

float Runtime::voiceSource(std::uint32_t source, std::uint32_t voice) const noexcept {
    if (source >= Matrix::kMaxSources || voice >= config_.maxVoices) {
        return 0.0f;
    }
    return voiceValues_[static_cast<std::size_t>(source) * stride_ + voice];
}

bool Runtime::voiceEnvelopeActive(std::uint32_t source, std::uint32_t voice) const noexcept {
    if (source >= Matrix::kMaxSources || voice >= config_.maxVoices) {
        return false;
    }
    const SourceState& state = voiceStates_[static_cast<std::size_t>(source) * stride_ + voice];
    return envelopeLanes_[source].active(static_cast<int>(voice)) || state.msegActive;
}

float Runtime::sourceValue(std::uint32_t source) const noexcept {
    return source < Matrix::kMaxSources ? globalValues_[source] : 0.0f;
}

std::uint32_t Runtime::snapshot(std::span<float> out) const noexcept {
    const std::uint32_t count = plan_ != nullptr ? static_cast<std::uint32_t>(std::min<std::size_t>(plan_->sources().size(), out.size())) : 0u;
    for (std::uint32_t s = 0; s < count; ++s) {
        out[s] = globalValues_[s];
    }
    return count;
}

} // namespace keel::mod
