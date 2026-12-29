#pragma once

#include <keel/base/platform.hpp>

#include <keel/events/event.hpp>
#include <keel/mod/voice_slot.hpp>

#include <array>
#include <cstdint>
#include <type_traits>

// Deterministic voice-slot allocation (docs/MODULATION.md §4; carried over from Substrate,
// ADR-0017). Maps note events to slot indices in [0, capacity()) so an engine keeps one stream
// per slot. A fixed table lives inside the object: nothing here allocates, every method is
// noexcept and O(capacity) with bounded loops, so all of it runs on the audio thread.
//
// Slot life cycle:
//
//     Free --noteOn--> Held --noteOff/allNotesOff--> Releasing --finished--> Free
//                       ^                              |
//                       +---- noteOn (retrigger) ------+       (also: steal -> Held)
//
// Matching: when both the event's note and the slot's note carry a host id, the ids decide;
// otherwise port, channel and key decide (a wildcard in the event matches anything). A note on
// that matches a non-free slot retriggers it, so a (port, channel, key) without ids is held by at
// most one slot and a note off is unambiguous.
//
// Stealing, when no slot is free: releasing slots first, then held ones. The victim is the minimum
// under a total order: the policy metric (Oldest: start sequence; Quietest: reported level;
// LowestNote/HighestNote: key), then the start sequence, then the slot index. Sequences are unique,
// so the result never depends on iteration details. Quietest excludes held voices younger than
// minStealAgeTicks (their level is still the attack's) unless that leaves no candidate.
// RoundRobin allocates the next free slot after the last one started so release tails are spread
// across the table, and steals like Oldest. None never steals: noteOn returns kNone and the note
// is dropped deterministically.
//
// A slot returned by noteOn may have been sounding an instant before (retrigger or steal): the
// engine restarts that slot's stream. finished() is honoured on Releasing slots only, so a late
// report for a stolen slot's old tail cannot free the note that took it.

namespace keel::voices {

inline constexpr std::uint32_t kMaxVoices = mod::kMaxVoices;

enum class StealPolicy : std::uint8_t { Oldest, Quietest, LowestNote, HighestNote, RoundRobin, None };

class Allocator {
public:
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;
    static constexpr std::uint32_t kDefaultMinStealAgeTicks = 2;

    enum class State : std::uint8_t { Free, Held, Releasing };

    constexpr Allocator() noexcept = default;

    /// Sets the polyphony (clamped to [1, kMaxVoices]) and the policy; every slot becomes Free
    /// and the counters restart, so the engine must silence its streams. Realtime-safe.
    void configure(std::uint32_t capacity, StealPolicy policy) noexcept KEEL_RT;

    /// Advances the age counter; once per control tick (only Quietest's age filter uses it).
    void tick() noexcept KEEL_RT;

    /// Allocates a slot for a note on: the slot already holding a matching note (retrigger, unless
    /// `allowRetrigger` is false, which unison voices use to take fresh slots for one identity),
    /// else the lowest free slot (RoundRobin: the next free slot after the last start), else a
    /// stolen slot; kNone when the policy is None and every slot is busy.
    [[nodiscard]] std::uint32_t noteOn(const events::NoteId& note, bool allowRetrigger = true) noexcept KEEL_RT;

    /// Marks the matching Held slot with the lowest start sequence as Releasing and returns it;
    /// kNone when nothing matches.
    [[nodiscard]] std::uint32_t noteOff(const events::NoteId& note) noexcept KEEL_RT;

    /// Marks every Held slot that `scope` addresses as Releasing, calling `onRelease(slot)` per
    /// slot in ascending order. `onRelease` must not allocate.
    template <class Fn>
    void releaseAll(const events::NoteId& scope, Fn&& onRelease) noexcept {
        for (std::uint32_t slot = 0; slot < capacity_; ++slot) {
            Slot& s = slots_[slot];
            if (s.state == State::Held && matches(s, scope)) {
                s.state = State::Releasing;
                onRelease(slot);
            }
        }
    }

    /// Returns a Releasing slot to Free (the engine's tail ended). Free: no-op. Held: ignored
    /// (a late report for a slot that was stolen or retriggered).
    void finished(std::uint32_t slot) noexcept KEEL_RT;
    /// Frees a slot in any state (a choke or a hard stop).
    void release(std::uint32_t slot) noexcept KEEL_RT;

    /// Records a slot's amplitude for the Quietest policy (NaN and negatives store as 0). Quietest
    /// steals by the level last reported, so report it once per control tick, from a value that is
    /// a function of the tick: the amplitude envelope at the tick, or the level of the audio
    /// rendered up to the tick when the engine renders tick by tick. A level reported once per host
    /// block makes the victim depend on the block plan (RS-12b). A slot a note starts reads 0 until
    /// its first report (a retrigger keeps the level), so among slots not yet reported Quietest
    /// takes the one Oldest would.
    void reportLevel(std::uint32_t slot, float level) noexcept KEEL_RT;
    void setMinStealAgeTicks(std::uint32_t ticks) noexcept { minStealAgeTicks_ = ticks; }
    [[nodiscard]] std::uint32_t minStealAgeTicks() const noexcept { return minStealAgeTicks_; }

    [[nodiscard]] State state(std::uint32_t slot) const noexcept { return slot < capacity_ ? slots_[slot].state : State::Free; }
    [[nodiscard]] bool isHeld(std::uint32_t slot) const noexcept { return state(slot) == State::Held; }
    [[nodiscard]] bool isReleasing(std::uint32_t slot) const noexcept { return state(slot) == State::Releasing; }
    [[nodiscard]] bool isFree(std::uint32_t slot) const noexcept { return state(slot) == State::Free; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] StealPolicy policy() const noexcept { return policy_; }
    /// Slots that are Held or Releasing.
    [[nodiscard]] std::uint32_t activeCount() const noexcept KEEL_RT;
    [[nodiscard]] std::uint32_t heldCount() const noexcept KEEL_RT;
    [[nodiscard]] const events::NoteId& note(std::uint32_t slot) const noexcept { return slots_[slot < capacity_ ? slot : 0].note; }
    /// The sequence assigned by the slot's last note on (1-based, strictly increasing).
    [[nodiscard]] std::uint64_t sequence(std::uint32_t slot) const noexcept { return slot < capacity_ ? slots_[slot].sequence : 0; }
    [[nodiscard]] float level(std::uint32_t slot) const noexcept { return slot < capacity_ ? slots_[slot].level : 0.0f; }
    [[nodiscard]] std::uint64_t steals() const noexcept { return steals_; }
    [[nodiscard]] std::uint32_t currentTick() const noexcept { return tickCounter_; }

private:
    struct Slot {
        State state = State::Free;
        events::NoteId note{};
        std::uint64_t sequence = 0;
        std::uint32_t birthTick = 0;
        float level = 0.0f;
    };

    [[nodiscard]] static bool matches(const Slot& slot, const events::NoteId& note) noexcept KEEL_RT;
    [[nodiscard]] bool stealsBefore(const Slot& candidate, const Slot& best) const noexcept KEEL_RT;
    [[nodiscard]] std::uint32_t findVictim(State candidateState, bool applyAgeFilter) const noexcept KEEL_RT;
    void start(Slot& target, const events::NoteId& note) noexcept KEEL_RT;

    std::array<Slot, kMaxVoices> slots_{};
    std::uint32_t capacity_ = kMaxVoices;
    StealPolicy policy_ = StealPolicy::Oldest;
    std::uint64_t sequenceCounter_ = 0;
    std::uint32_t tickCounter_ = 0;
    std::uint32_t minStealAgeTicks_ = kDefaultMinStealAgeTicks;
    std::uint32_t lastStarted_ = kMaxVoices - 1;
    std::uint64_t steals_ = 0;
};

static_assert(std::is_trivially_copyable_v<Allocator>, "the allocator owns no heap memory");

} // namespace keel::voices
