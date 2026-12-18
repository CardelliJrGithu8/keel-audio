#pragma once

#include <keel/base/assert.hpp>
#include <keel/base/platform.hpp>
#include <keel/base/roles.hpp>
#include <keel/events/event.hpp>
#include <keel/events/midi1.hpp>
#include <keel/events/ump.hpp>

#include <cstdint>
#include <span>
#include <vector>

// Fixed-capacity, frame-ordered event list for one block (ADR-0006).
//
// Insertion keeps the list ordered by frame and stable among equal frames (a note off and a note
// on at the same frame keep their arrival order). Hosts deliver events mostly in order, so the
// insertion point is searched from the back; a burst of out-of-order events costs a memmove.
//
// A full stream never waits (RS-13): one event is dropped and counted, and which one is the
// declared policy. It is the newest arrival, except that a release (isRelease below) is not
// refused while the stream holds anything else: it displaces the newest non-release event, and
// that one is the drop. The two losses do not sound alike. A lost controller value or expression
// point is a step the next one corrects; a lost note off is a note held for ever. And a plain
// "refuse the newest" loses exactly the note off, because a host that delivers in time order, as
// CLAP hosts do, puts the release at the end of a dense block, after the stream has filled.
// Only a stream that holds nothing but releases refuses a release.
//
// So a stream filled from empty keeps a function of the arrival order alone: the first releases
// to arrive, up to the capacity, then the first non-releases to arrive in the room they leave.
// The dropped count is the number of pushes past the capacity, as before. What a block carries
// still depends on how the host cut the timeline, so past the capacity the output is not
// partition-independent (RS-12b); the policy only decides which kind of loss that is. Admitting a
// release into a full stream costs a scan for the newest non-release and one shift of the events
// between it and the release's place: bounded by the capacity, like an out-of-order insertion. A
// stream holding only releases refuses one without scanning (it counts what it holds).
//
// Threads: single owner per block (the adapter fills the input stream, the product reads it and
// fills the output stream). Allocation: at construction only.

namespace keel::events {

/// The most events one host block brings into a plug-in: the capacity of the VST3 and CLAP adapters'
/// input and output Streams, and the block mod::Runtime sizes its controller queue for
/// (Runtime::kPendingControllers). One number for both, so that an adapter's capacity cannot be raised
/// alone and quietly reopen the queue's overflow; each adapter asserts it at compile time. The
/// standalone host's capacity is an option and `keel render` sizes its stream to the timeline, so
/// either can bring more: past the queue, the runtime lands the oldest change early and counts it.
inline constexpr std::uint32_t kBlockEventCapacity = 1024;

/// The events a full Stream admits ahead of the rest, because losing one leaves sound held: a
/// note off or choke, and a raw MIDI 1.0 message or UMP packet that means the same
/// (midi1::isRelease, ump::isRelease). NoteEnd is not one: it reports a voice already finished.
[[nodiscard]] constexpr bool isRelease(const Event& event) noexcept {
    switch (event.kind) {
    case EventKind::NoteOff:
    case EventKind::NoteChoke:
        return true;
    case EventKind::Midi1:
        return midi1::isRelease(event.midi1);
    case EventKind::Ump:
        return ump::isRelease(event.ump);
    default:
        return false;
    }
}

class Stream {
public:
    Stream(const base::NonRealtime& nrt, std::uint32_t capacity) {
        static_cast<void>(nrt);
        events_.resize(capacity);
    }

    /// Inserts in frame order, after every event already at the same frame. True when `event` is
    /// admitted. On a full stream one event is dropped and counted: `event` itself (false), or,
    /// when `event` is a release and the stream holds a non-release, the newest non-release,
    /// which `event` replaces (true).
    bool push(const Event& event) noexcept {
        // `hole` is the free slot the insertion shifts toward: the end of the list, or the slot of
        // the event a release displaces. `count` is the list's length with the hole included.
        std::uint32_t hole = size_;
        std::uint32_t count = size_ + 1;
        if (size_ >= events_.size()) {
            // A stream holding nothing but releases refuses at once, without the scan: otherwise a
            // panic burst of note offs past the capacity paid a scan of every slot each (the batch
            // review of 2026-09-23). Each displacement uses up one held non-release, so the scans
            // in one block are at most one per non-release held - the capacity squared at worst,
            // the same order as the worst out-of-order insertion.
            hole = isRelease(event) && nonReleases_ > 0 ? newestNonRelease() : kNone;
            ++dropped_;
            if (hole == kNone) {
                return false;
            }
            --nonReleases_; // a release took a non-release's place
            count = size_;
        } else {
            ++size_;
            nonReleases_ += isRelease(event) ? 0u : 1u;
        }
        // Only one of the two loops moves anything. Left of the hole, events at later frames step
        // right; right of the hole (after a displacement), events at or before the frame step
        // left. Either way the new event lands after every event at its own frame.
        std::uint32_t position = hole;
        while (position > 0 && events_[position - 1].frame > event.frame) {
            events_[position] = events_[position - 1];
            --position;
        }
        while (position + 1 < count && events_[position + 1].frame <= event.frame) {
            events_[position] = events_[position + 1];
            ++position;
        }
        events_[position] = event;
        events_[position].sequence = nextSequence_++;
        return true;
    }

    void clear() noexcept {
        size_ = 0;
        nonReleases_ = 0;
    }

    [[nodiscard]] std::uint32_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] std::uint32_t capacity() const noexcept { return static_cast<std::uint32_t>(events_.size()); }
    [[nodiscard]] std::uint64_t dropped() const noexcept { return dropped_; }
    void resetDropped() noexcept { dropped_ = 0; }

    [[nodiscard]] std::span<const Event> events() const noexcept { return std::span<const Event>(events_.data(), size_); }
    [[nodiscard]] const Event& operator[](std::uint32_t index) const noexcept {
        KEEL_EXPECT(index < size_);
        return events_[index];
    }
    [[nodiscard]] const Event* begin() const noexcept { return events_.data(); }
    [[nodiscard]] const Event* end() const noexcept { return events_.data() + size_; }

    /// Events with begin <= frame < end, in order. Two binary searches, no allocation.
    [[nodiscard]] std::span<const Event> inRange(Frames begin, Frames end) const noexcept {
        const std::uint32_t first = lowerBound(begin);
        const std::uint32_t last = lowerBound(end);
        return std::span<const Event>(events_.data() + first, last - first);
    }

    /// Index of the first event at or after `frame` (size() when none).
    [[nodiscard]] std::uint32_t lowerBound(Frames frame) const noexcept {
        std::uint32_t low = 0;
        std::uint32_t high = size_;
        while (low < high) {
            const std::uint32_t mid = low + (high - low) / 2;
            if (events_[mid].frame < frame) {
                low = mid + 1;
            } else {
                high = mid;
            }
        }
        return low;
    }

    /// Shifts every event by `-frames` and drops the ones that fall before frame 0: the adapter's
    /// tool for carrying events received with a zero-length block into the next one.
    void rebase(Frames frames) noexcept {
        std::uint32_t write = 0;
        nonReleases_ = 0;
        for (std::uint32_t i = 0; i < size_; ++i) {
            if (events_[i].frame >= frames) {
                events_[write] = events_[i];
                events_[write].frame -= frames;
                nonReleases_ += isRelease(events_[write]) ? 0u : 1u;
                ++write;
            }
        }
        size_ = write;
    }

private:
    static constexpr std::uint32_t kNone = 0xFFFFFFFFu;

    /// Index of the most recently pushed event that is not a release; kNone when every event is
    /// one. Sequence numbers count pushes, so the newest is the one the fewest pushes ago. That
    /// distance is taken in unsigned arithmetic, which stays right across the counter's wrap as
    /// long as every held event was pushed within the last 2^32 pushes: an adapter clears its
    /// stream every block, long before that.
    [[nodiscard]] std::uint32_t newestNonRelease() const noexcept {
        std::uint32_t newest = kNone;
        std::uint32_t newestAge = 0;
        for (std::uint32_t i = 0; i < size_; ++i) {
            if (isRelease(events_[i])) {
                continue;
            }
            const std::uint32_t age = nextSequence_ - 1u - events_[i].sequence;
            if (newest == kNone || age < newestAge) {
                newest = i;
                newestAge = age;
            }
        }
        return newest;
    }

    std::vector<Event> events_;
    std::uint32_t size_ = 0;
    std::uint32_t nonReleases_ = 0; ///< held events that are not releases: what a release may displace
    std::uint32_t nextSequence_ = 0;
    std::uint64_t dropped_ = 0;
};

} // namespace keel::events
