#include <keel/voices/allocator.hpp>

#include <keel/base/assert.hpp>

namespace keel::voices {

void Allocator::configure(std::uint32_t capacity, StealPolicy policy) noexcept KEEL_RT {
    capacity_ = capacity < 1 ? 1 : (capacity > kMaxVoices ? kMaxVoices : capacity);
    policy_ = policy;
    sequenceCounter_ = 0;
    tickCounter_ = 0;
    lastStarted_ = capacity_ - 1;
    steals_ = 0;
    for (Slot& s : slots_) {
        s = Slot{};
    }
}

void Allocator::tick() noexcept KEEL_RT { ++tickCounter_; }

bool Allocator::matches(const Slot& slot, const events::NoteId& note) noexcept KEEL_RT {
    if (note.id >= 0 && slot.note.id >= 0) {
        return note.id == slot.note.id;
    }
    // Identity by address: every field the event sets must agree with the slot's note.
    return (note.port == events::NoteId::kAny || note.port == slot.note.port) &&
           (note.channel == events::NoteId::kAny || note.channel == slot.note.channel) &&
           (note.key == events::NoteId::kAny || note.key == slot.note.key);
}

void Allocator::start(Slot& target, const events::NoteId& note) noexcept KEEL_RT {
    target.state = State::Held;
    target.note = note;
    target.sequence = ++sequenceCounter_;
    target.birthTick = tickCounter_;
    target.level = 0.0f;
}

bool Allocator::stealsBefore(const Slot& candidate, const Slot& best) const noexcept KEEL_RT {
    switch (policy_) {
    case StealPolicy::Quietest:
        if (candidate.level != best.level) {
            return candidate.level < best.level;
        }
        break;
    case StealPolicy::LowestNote:
        if (candidate.note.key != best.note.key) {
            return candidate.note.key < best.note.key;
        }
        break;
    case StealPolicy::HighestNote:
        if (candidate.note.key != best.note.key) {
            return candidate.note.key > best.note.key;
        }
        break;
    case StealPolicy::Oldest:
    case StealPolicy::RoundRobin:
    case StealPolicy::None:
        break;
    }
    return candidate.sequence < best.sequence; // unique: decides every remaining tie
}

std::uint32_t Allocator::findVictim(State candidateState, bool applyAgeFilter) const noexcept KEEL_RT {
    std::uint32_t best = kNone;
    for (std::uint32_t slot = 0; slot < capacity_; ++slot) {
        const Slot& s = slots_[slot];
        if (s.state != candidateState) {
            continue;
        }
        if (applyAgeFilter && tickCounter_ - s.birthTick < minStealAgeTicks_) { // modular: survives wrap
            continue;
        }
        if (best == kNone || stealsBefore(s, slots_[best])) {
            best = slot;
        }
    }
    return best;
}

std::uint32_t Allocator::noteOn(const events::NoteId& note, bool allowRetrigger) noexcept KEEL_RT {
    // 1. Retrigger a slot that already holds (or is releasing) this note.
    for (std::uint32_t slot = 0; allowRetrigger && slot < capacity_; ++slot) {
        Slot& s = slots_[slot];
        if (s.state != State::Free && matches(s, note)) {
            s.state = State::Held;
            s.note = note;
            s.sequence = ++sequenceCounter_;
            s.birthTick = tickCounter_;
            // The level is kept: the voice continues legato from its current amplitude.
            lastStarted_ = slot;
            return slot;
        }
    }
    // 2. A free slot: the lowest, or the next one after the last start for round robin.
    for (std::uint32_t i = 0; i < capacity_; ++i) {
        const std::uint32_t slot = policy_ == StealPolicy::RoundRobin ? (lastStarted_ + 1 + i) % capacity_ : i;
        Slot& s = slots_[slot];
        if (s.state == State::Free) {
            start(s, note);
            lastStarted_ = slot;
            return slot;
        }
    }
    // 3. Steal: releasing voices first, then held voices.
    if (policy_ == StealPolicy::None) {
        return kNone;
    }
    std::uint32_t victim = findVictim(State::Releasing, false);
    if (victim == kNone) {
        const bool ageFilter = policy_ == StealPolicy::Quietest && minStealAgeTicks_ > 0;
        victim = findVictim(State::Held, ageFilter);
        if (victim == kNone && ageFilter) {
            victim = findVictim(State::Held, false);
        }
    }
    if (victim == kNone) {
        return kNone;
    }
    ++steals_;
    start(slots_[victim], note);
    lastStarted_ = victim;
    return victim;
}

std::uint32_t Allocator::noteOff(const events::NoteId& note) noexcept KEEL_RT {
    std::uint32_t best = kNone;
    for (std::uint32_t slot = 0; slot < capacity_; ++slot) {
        const Slot& s = slots_[slot];
        if (s.state == State::Held && matches(s, note) && (best == kNone || s.sequence < slots_[best].sequence)) {
            best = slot;
        }
    }
    if (best != kNone) {
        slots_[best].state = State::Releasing;
    }
    return best;
}

void Allocator::finished(std::uint32_t slot) noexcept KEEL_RT {
    if (slot >= capacity_) {
        return;
    }
    Slot& s = slots_[slot];
    if (s.state == State::Releasing) {
        s = Slot{};
    }
    // Held: a late report for a slot that was stolen or retriggered; honouring it would hand the
    // slot to two notes.
}

void Allocator::release(std::uint32_t slot) noexcept KEEL_RT {
    if (slot < capacity_) {
        slots_[slot] = Slot{};
    }
}

void Allocator::reportLevel(std::uint32_t slot, float level) noexcept KEEL_RT {
    if (slot >= capacity_ || slots_[slot].state == State::Free) {
        return;
    }
    slots_[slot].level = level > 0.0f ? level : 0.0f; // NaN and negatives become 0: the order stays total
}

std::uint32_t Allocator::activeCount() const noexcept KEEL_RT {
    std::uint32_t count = 0;
    for (std::uint32_t slot = 0; slot < capacity_; ++slot) {
        count += slots_[slot].state != State::Free ? 1u : 0u;
    }
    return count;
}

std::uint32_t Allocator::heldCount() const noexcept KEEL_RT {
    std::uint32_t count = 0;
    for (std::uint32_t slot = 0; slot < capacity_; ++slot) {
        count += slots_[slot].state == State::Held ? 1u : 0u;
    }
    return count;
}

} // namespace keel::voices
