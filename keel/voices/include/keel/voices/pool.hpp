#pragma once

#include <keel/base/roles.hpp>
#include <keel/events/event.hpp>
#include <keel/mod/runtime.hpp>
#include <keel/mod/voice_slot.hpp>
#include <keel/voices/allocator.hpp>

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

// The voice pool (docs/MODULATION.md §4): note events in, voices out. A pool owns an Allocator
// and one mod::VoiceSlot per voice, starts `unison` voices per note with detune and pan spread,
// routes note expression and pressure to the voices a NoteId addresses (host ids, or MPE
// channels with the key wildcarded), releases and frees voices, and forwards note starts and
// ends to a mod::Runtime when one is attached.
//
// Events land on the control grid: handle() queues an event for a control tick (the first tick
// at or after its frame) and tick() lands the due ones in arrival order, so what a tick sees,
// which voice a note takes and when an envelope gates never depend on how the host cut the
// block (RS-12b). The product restarts its per-voice DSP state for the voices tick() reports
// as started.
//
// Events due at one tick land in the host's arrival order, whatever their kinds. A note on and
// then its note off at one frame is a note of no length: the voice starts and is released, not
// held. A note off and then a note on of the same note retriggers the voice, held. A rule by kind
// (every release before every start at one time) would hang the first case, so none is applied.
// The one pair arrival order cannot tell apart is a new note on followed by the old note's off
// for the same key without host ids: that is the note of no length again, so the new note is cut
// rather than hung. Host note ids make the two notes distinct and remove the ambiguity.
//
// The queue is bounded (kPendingEvents, sized so that what a VST3, CLAP or standalone block
// brings fits whenever blocks are at least one control interval long). When it is full, handle()
// makes room by landing the oldest queued event at once, in arrival order, counted in
// eventsLandedEarly() (RS-13), and the next tick() reports the voices such landings started along
// with its own. Order is what matters: landing the new event at once instead, as the pool did
// until 2026-09-23, let a note off overtake its own queued note on, and that voice was held for
// good. Landing early takes notes off the grid, so while the queue overflows the output can
// depend on the block plan, the one exception to the grid rule above and a counted one; but no
// voice is left held.
//
// Threads: configure on Control; everything else on the realtime thread. No allocation after
// configure.

namespace keel::voices {

inline constexpr std::uint32_t kMaxUnison = 8;

struct Voice {
    std::uint32_t unisonIndex = 0;  ///< 0..unisonCount - 1
    std::uint32_t unisonCount = 1;
    float detuneSemitones = 0.0f;   ///< this voice's share of the unison spread
    float pan = 0.5f;               ///< 0 left .. 1 right
    std::uint64_t group = 0;        ///< the note start the voice belongs to (shared by unison voices)
};

class Pool {
public:
    struct Config {
        std::uint32_t capacity = 16;              ///< voices, at most kMaxVoices
        StealPolicy policy = StealPolicy::Oldest;
        std::uint32_t unison = 1;                 ///< voices per note, at most kMaxUnison
        float detuneCents = 0.0f;                 ///< total spread between the outermost unison voices
        float stereoSpread = 0.0f;                ///< 0..1 pan spread between the outermost unison voices
    };
    /// Events waiting for their tick. When a host's blocks are at least one control interval long,
    /// every block runs a tick, so before a block's first tick the queue holds that block's events
    /// and at most those of the one tick cell the block before ended in: two blocks' worth. 2048 is
    /// twice the 1024 events a VST3 or CLAP block carries (the standalone host carries 512), so what
    /// those hosts deliver always fits. It stops fitting when blocks shorter than a control interval
    /// pile several blocks into one tick cell, or when a stream larger than the adapters' brings
    /// more than 1024 events in one block (the offline renderer's holds the whole timeline): then
    /// handle()'s overflow policy applies, and the output may depend on the block plan. A power of
    /// two, the queue being a ring.
    static constexpr std::uint32_t kPendingEvents = 2048;
    static_assert((kPendingEvents & (kPendingEvents - 1)) == 0, "the queue's ring indexes with a mask");

    /// Sizes the tables. Control.
    void configure(const base::NonRealtime& nrt, const Config& config);
    /// Attaches (or detaches, with null) the runtime that receives note hooks.
    void attach(mod::Runtime* runtime) noexcept { runtime_ = runtime; }
    /// Changes unison, detune and spread for notes landing from now on. Realtime-safe.
    void setUnison(std::uint32_t voices, float detuneCents, float stereoSpread) noexcept;

    /// Queues `event` for control tick `tickIndex`, the first tick at or after its frame; it
    /// lands in tick(). Note on, note off, choke, expression and raw MIDI channel pressure are
    /// accepted (true); other kinds are ignored (false), as is everything before configure. A full
    /// queue first lands its oldest entry at its own tick index, never `event` ahead of it, and
    /// counts it in eventsLandedEarly(). Realtime-safe.
    bool handle(const events::Event& event, std::int64_t tickIndex) noexcept;
    /// Lands the queued events whose tick has come, in arrival order (note on allocates up to
    /// `unison` voices, the runtime gating their envelopes at this tick; note off releases;
    /// choke frees; expression and pressure reach the voices they address), then ages the
    /// allocator once per tick index. Returns how many voices started at this tick, counting
    /// those an overflow landed early since the last tick: the product restarts their streams
    /// (startedVoice(i), i < startedCount()). Realtime-safe.
    std::uint32_t tick(std::int64_t tickIndex) noexcept;
    [[nodiscard]] std::uint32_t startedCount() const noexcept { return startedCount_; }
    [[nodiscard]] std::uint32_t startedVoice(std::uint32_t index) const noexcept { return index < startedCount_ ? started_[index] : Allocator::kNone; }
    [[nodiscard]] std::uint32_t pendingEvents() const noexcept { return pendingCount_; }

    /// The product's tail for `voice` ended: the voice returns to the pool (Releasing only).
    void finished(std::uint32_t voice) noexcept;
    /// Stops every voice at once and forgets the queue (reset).
    void releaseAll() noexcept;
    /// The voice's level for the Quietest policy, once per control tick from a value that is a
    /// function of the tick (Allocator::reportLevel). A processor model reports from modulate(),
    /// after tick(): every tick of a block runs before process(), so a level reported from
    /// process() is the block's, and the voice a later steal takes would depend on the block plan.
    void reportLevel(std::uint32_t voice, float level) noexcept { allocator_.reportLevel(voice, level); }

    [[nodiscard]] std::uint32_t capacity() const noexcept { return allocator_.capacity(); }
    [[nodiscard]] bool active(std::uint32_t voice) const noexcept { return voice < slots_.size() && slots_[voice].active; }
    [[nodiscard]] bool held(std::uint32_t voice) const noexcept { return voice < slots_.size() && slots_[voice].gate; }
    [[nodiscard]] std::uint32_t activeCount() const noexcept { return allocator_.activeCount(); }
    [[nodiscard]] std::uint64_t steals() const noexcept { return allocator_.steals(); }
    [[nodiscard]] std::uint64_t notesStarted() const noexcept { return notesStarted_; }
    [[nodiscard]] std::uint64_t notesDropped() const noexcept { return notesDropped_; }
    /// Events a full queue landed before their tick (RS-13's counter for the queue). While it
    /// stays zero, every event the pool was handed landed on the grid.
    [[nodiscard]] std::uint64_t eventsLandedEarly() const noexcept { return eventsLandedEarly_; }
    [[nodiscard]] const mod::VoiceSlot& slot(std::uint32_t voice) const noexcept { return slots_[voice < slots_.size() ? voice : 0]; }
    [[nodiscard]] std::span<const mod::VoiceSlot> slots() const noexcept { return slots_; }
    [[nodiscard]] const Voice& voice(std::uint32_t index) const noexcept { return voices_[index < voices_.size() ? index : 0]; }
    [[nodiscard]] const Allocator& allocator() const noexcept { return allocator_; }
    [[nodiscard]] const Config& config() const noexcept { return config_; }

private:
    struct PendingEvent {
        std::int64_t tick;
        events::Event event;
    };

    std::uint32_t land(const events::Event& event, std::int64_t tickIndex) noexcept;
    void landOldest() noexcept;
    [[nodiscard]] std::uint32_t pendingAt(std::uint32_t index) const noexcept { return (pendingHead_ + index) & (kPendingEvents - 1); }
    void startVoice(std::uint32_t voice, const events::NoteOn& on, std::uint32_t unisonIndex, std::uint32_t unisonCount, std::int64_t tickIndex) noexcept;
    void releaseVoice(std::uint32_t voice, float releaseVelocity, std::int64_t tickIndex) noexcept;
    void freeVoice(std::uint32_t voice) noexcept;
    void noteStarted(std::uint32_t voice) noexcept;

    Config config_{};
    Allocator allocator_{};
    std::vector<mod::VoiceSlot> slots_;
    std::vector<Voice> voices_;
    mod::Runtime* runtime_ = nullptr;
    std::vector<PendingEvent> pending_; ///< a ring of kPendingEvents in arrival order, sized by configure
    std::uint32_t pendingHead_ = 0;     ///< the oldest entry
    std::uint32_t pendingCount_ = 0;
    std::uint32_t started_[kMaxVoices] = {};
    std::uint32_t startedCount_ = 0;
    std::uint32_t startedEarly_ = 0;    ///< entries of started_ that early landings made since the last tick
    std::int64_t lastTick_ = std::numeric_limits<std::int64_t>::min();
    std::uint64_t groupCounter_ = 0;
    std::uint64_t notesStarted_ = 0;
    std::uint64_t notesDropped_ = 0;
    std::uint64_t eventsLandedEarly_ = 0;
    std::uint32_t unison_ = 1;
    float detuneCents_ = 0.0f;
    float stereoSpread_ = 0.0f;
};

} // namespace keel::voices
