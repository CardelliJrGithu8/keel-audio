#include <keel/voices/pool.hpp>

#include <algorithm>

namespace keel::voices {

void Pool::configure(const base::NonRealtime& nrt, const Config& config) {
    static_cast<void>(nrt);
    config_ = config;
    config_.capacity = std::clamp<std::uint32_t>(config.capacity, 1, kMaxVoices);
    allocator_.configure(config_.capacity, config_.policy);
    slots_.assign(config_.capacity, mod::VoiceSlot{});
    voices_.assign(config_.capacity, Voice{});
    pending_.assign(kPendingEvents, PendingEvent{});
    setUnison(config.unison, config.detuneCents, config.stereoSpread);
    pendingHead_ = 0;
    pendingCount_ = 0;
    startedCount_ = 0;
    startedEarly_ = 0;
    lastTick_ = std::numeric_limits<std::int64_t>::min();
    groupCounter_ = 0;
    notesStarted_ = 0;
    notesDropped_ = 0;
    eventsLandedEarly_ = 0;
}

void Pool::setUnison(std::uint32_t voices, float detuneCents, float stereoSpread) noexcept {
    unison_ = std::clamp<std::uint32_t>(voices, 1, std::min(kMaxUnison, config_.capacity));
    detuneCents_ = detuneCents >= 0.0f ? detuneCents : 0.0f;
    stereoSpread_ = std::clamp(stereoSpread, 0.0f, 1.0f);
}

void Pool::noteStarted(std::uint32_t voice) noexcept {
    // A voice taken twice within one tick is reported once: the product restarts it for the
    // note it holds now.
    for (std::uint32_t i = 0; i < startedCount_; ++i) {
        if (started_[i] == voice) {
            return;
        }
    }
    if (startedCount_ < kMaxVoices) {
        started_[startedCount_++] = voice;
    }
}

void Pool::startVoice(std::uint32_t voice, const events::NoteOn& on, std::uint32_t unisonIndex, std::uint32_t unisonCount, std::int64_t tickIndex) noexcept {
    mod::VoiceSlot& slot = slots_[voice];
    slot = mod::VoiceSlot{};
    slot.active = true;
    slot.gate = true;
    slot.note = on.note;
    slot.velocity = std::clamp(on.velocity, 0.0f, 1.0f);
    slot.key = static_cast<float>(on.note.key >= 0 ? on.note.key : 60) + on.tuning;
    slot.sequence = allocator_.sequence(voice);
    slot.startTick = tickIndex;
    Voice& v = voices_[voice];
    v.unisonIndex = unisonIndex;
    v.unisonCount = unisonCount;
    v.group = groupCounter_;
    if (unisonCount > 1) {
        // Voices spread evenly over [-1, 1]: the outermost pair carries the full detune and pan.
        const float position = -1.0f + 2.0f * static_cast<float>(unisonIndex) / static_cast<float>(unisonCount - 1);
        v.detuneSemitones = position * detuneCents_ * 0.5f / 100.0f;
        v.pan = 0.5f + position * stereoSpread_ * 0.5f;
    } else {
        v.detuneSemitones = 0.0f;
        v.pan = 0.5f;
    }
    if (runtime_ != nullptr) {
        runtime_->noteOn(voice, slot);
    }
    noteStarted(voice);
}

void Pool::releaseVoice(std::uint32_t voice, float releaseVelocity, std::int64_t tickIndex) noexcept {
    mod::VoiceSlot& slot = slots_[voice];
    slot.gate = false;
    slot.releaseVelocity = std::clamp(releaseVelocity, 0.0f, 1.0f);
    if (runtime_ != nullptr) {
        runtime_->noteOff(voice, tickIndex);
    }
}

void Pool::freeVoice(std::uint32_t voice) noexcept {
    mod::VoiceSlot& slot = slots_[voice];
    if (slot.gate && runtime_ != nullptr) {
        runtime_->noteOff(voice);
    }
    slot.active = false;
    slot.gate = false;
}

bool Pool::handle(const events::Event& event, std::int64_t tickIndex) noexcept {
    switch (event.kind) {
    case events::EventKind::NoteOn:
    case events::EventKind::NoteOff:
    case events::EventKind::NoteChoke:
    case events::EventKind::NoteExpression:
        break;
    case events::EventKind::Midi1:
        if (event.midi1.status() != 0xD0) {
            return false; // everything but channel pressure is the product's
        }
        break;
    default:
        return false;
    }
    if (pending_.empty()) {
        return false; // not configured
    }
    if (pendingCount_ == kPendingEvents) {
        // Full: the oldest entry goes first, so no event ever lands ahead of one that arrived
        // before it. The new event landing at once instead could be the note off of a note on
        // still queued, which then started a voice nothing would release.
        landOldest();
    }
    pending_[pendingAt(pendingCount_)] = PendingEvent{tickIndex, event};
    ++pendingCount_;
    return true;
}

void Pool::landOldest() noexcept {
    if (startedEarly_ == 0) {
        startedCount_ = 0; // the last tick's starts were the product's to read at that tick
    }
    const PendingEvent& oldest = pending_[pendingHead_];
    static_cast<void>(land(oldest.event, oldest.tick));
    pendingHead_ = pendingAt(1);
    --pendingCount_;
    ++eventsLandedEarly_;
    startedEarly_ = startedCount_; // reported with the next tick's, so their streams restart
}

std::uint32_t Pool::tick(std::int64_t tickIndex) noexcept {
    startedCount_ = startedEarly_;
    startedEarly_ = 0;
    std::uint32_t kept = 0;
    for (std::uint32_t i = 0; i < pendingCount_; ++i) {
        const PendingEvent& entry = pending_[pendingAt(i)];
        if (tickIndex >= entry.tick) {
            static_cast<void>(land(entry.event, tickIndex));
        } else {
            pending_[pendingAt(kept++)] = entry; // kept <= i: never over an entry not yet read
        }
    }
    pendingCount_ = kept;
    if (tickIndex != lastTick_) {
        allocator_.tick();
        lastTick_ = tickIndex;
    }
    return startedCount_;
}

std::uint32_t Pool::land(const events::Event& event, std::int64_t tickIndex) noexcept {
    switch (event.kind) {
    case events::EventKind::NoteOn: {
        const std::uint32_t count = unison_;
        std::uint32_t started = 0;
        ++groupCounter_;
        for (std::uint32_t u = 0; u < count; ++u) {
            // The first unison voice may retrigger a slot already holding the note; the others
            // take fresh slots under the same identity, so a note off releases them together.
            const std::uint32_t voice = allocator_.noteOn(event.noteOn.note, u == 0);
            if (voice == Allocator::kNone) {
                break;
            }
            if (slots_[voice].active && slots_[voice].gate && runtime_ != nullptr) {
                runtime_->noteOff(voice); // stolen or retriggered: the previous note ends for the runtime
            }
            startVoice(voice, event.noteOn, u, count, tickIndex);
            ++started;
        }
        if (started == 0) {
            ++notesDropped_;
        } else {
            ++notesStarted_;
        }
        return started;
    }
    case events::EventKind::NoteOff: {
        std::uint32_t released = 0;
        allocator_.releaseAll(event.noteOff.note, [&](std::uint32_t voice) noexcept {
            releaseVoice(voice, event.noteOff.velocity, tickIndex);
            ++released;
        });
        return released;
    }
    case events::EventKind::NoteChoke: {
        const events::NoteId& id = event.noteRef.note;
        std::uint32_t choked = 0;
        for (std::uint32_t v = 0; v < slots_.size(); ++v) {
            if (slots_[v].active && id.matches(slots_[v].note)) {
                freeVoice(v);
                allocator_.release(v);
                ++choked;
            }
        }
        return choked;
    }
    case events::EventKind::NoteExpression: {
        const events::NoteId& id = event.expression.note;
        std::uint32_t touched = 0;
        for (std::uint32_t v = 0; v < slots_.size(); ++v) {
            if (!slots_[v].active || !id.matches(slots_[v].note)) {
                continue;
            }
            mod::VoiceSlot& slot = slots_[v];
            const auto kind = static_cast<int>(event.expression.kind);
            slot.expression[kind] = static_cast<float>(event.expression.value);
            if (event.expression.kind == events::ExpressionKind::Pressure) {
                slot.pressure = std::clamp(static_cast<float>(event.expression.value), 0.0f, 1.0f);
            }
            ++touched;
        }
        return touched;
    }
    case events::EventKind::Midi1: {
        // Channel pressure addresses the channel's voices.
        std::uint32_t touched = 0;
        const float pressure = static_cast<float>(event.midi1.bytes[1] & 0x7F) / 127.0f;
        for (std::uint32_t v = 0; v < slots_.size(); ++v) {
            if (slots_[v].active && slots_[v].note.channel == static_cast<std::int16_t>(event.midi1.channel()) &&
                (slots_[v].note.port == events::NoteId::kAny || slots_[v].note.port == static_cast<std::int16_t>(event.midi1.port))) {
                slots_[v].pressure = pressure;
                slots_[v].expression[static_cast<int>(events::ExpressionKind::Pressure)] = pressure;
                ++touched;
            }
        }
        return touched;
    }
    default:
        return 0;
    }
}

void Pool::finished(std::uint32_t voice) noexcept {
    if (voice >= slots_.size() || !allocator_.isReleasing(voice)) {
        return;
    }
    allocator_.finished(voice);
    freeVoice(voice);
}

void Pool::releaseAll() noexcept {
    pendingHead_ = 0;
    pendingCount_ = 0;
    startedCount_ = 0;
    startedEarly_ = 0;
    for (std::uint32_t v = 0; v < slots_.size(); ++v) {
        if (slots_[v].active) {
            freeVoice(v);
        }
        allocator_.release(v);
    }
}

} // namespace keel::voices
