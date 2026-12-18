#pragma once

#include <keel/base/roles.hpp>
#include <keel/rt/spsc_queue.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

// The host's echoes of the values this plug-in reported (the 2026-09-30 parameter review, its
// critic's K2).
//
// In VST3 an editor edit reaches the audio thread twice: through the ValueStore at the next block,
// and again when the host sends back what IComponentHandler::performEdit told it, as a point in a
// later process() call. Without this, the second arrival was applied like any host value, so a
// newer edit was reverted to an older one until its own echo came - the tail of every drag, and a
// High Wired Nerves Generate press counted twice when two presses came closer together than the
// host's echo. ADR-0007 described an echo rule ("the next host value is the echo") that nothing
// wired, and a count of echoes cannot tell an echo from automation that arrives meanwhile.
//
// So echoes are recognised by VALUE. The main thread records each value just before it reports it;
// the audio thread takes those records at the start of every process() call, before any of the
// host's points. A host point for the parameter that equals a value waiting there is an echo: it is
// dropped, together with every older value still waiting (a host may send only the last of several).
// A value that was never reported is the host's own - automation, or an edit in its own interface -
// and is applied; it also clears what waits for the parameter, so a stale record can never swallow
// a later genuine value that happens to match it. A record the host never echoes is forgotten after
// `timeout` frames of processing.
//
// The record goes in before performEdit, and the host can only send the echo after performEdit
// returns, through its own hand-off to the audio thread: so the audio thread always has the record
// when the echo arrives.
//
// Threads: prepare and clear on the main thread while the audio thread is stopped; sent on the main
// thread (the queue's single producer); collect and isEcho on the audio thread (its single
// consumer). Realtime: sent, collect and isEcho allocate nothing, take no lock and are bounded by the
// queue's capacity and the values a parameter keeps waiting.

namespace keel::formats::vst3::detail {

class EchoFilter {
public:
    /// Values a parameter keeps waiting for their echoes; when full the oldest is forgotten, and
    /// its echo, should it still come, is applied as before this filter existed.
    static constexpr std::uint32_t kWaitingPerParameter = 8;

    /// Sizes for `parameters` and a queue of `capacity` records. Main thread; allocates.
    void prepare(const base::NonRealtime& nrt, std::uint32_t parameters, std::uint32_t capacity) {
        queue_.emplace(nrt, capacity);
        waiting_.assign(parameters, Waiting{});
    }

    /// Main thread: `normalized` is about to be reported for `param`. A full queue (the audio thread
    /// not running) loses the record, and the echo is then applied as a host value.
    void sent(std::uint32_t param, float normalized) noexcept {
        if (!queue_.has_value() || !queue_->push(Sent{param, normalized})) {
            lost_.fetch_add(1u, std::memory_order_relaxed);
        }
    }

    /// Audio thread, once per process() call before the host's points: takes the records the main
    /// thread made. `now` counts frames processed; a record waits until `now` passes the time it was
    /// taken plus `timeout`.
    void collect(std::int64_t now, std::int64_t timeout) noexcept {
        if (!queue_.has_value()) {
            return;
        }
        Sent record{};
        std::uint32_t taken = 0;
        const std::uint32_t limit = queue_->size(); // what is there now: the main thread may add more
        while (taken < limit && queue_->pop(record)) {
            ++taken;
            if (record.param >= waiting_.size()) {
                continue;
            }
            Waiting& waiting = waiting_[record.param];
            if (waiting.count == kWaitingPerParameter) {
                for (std::uint32_t i = 1; i < kWaitingPerParameter; ++i) {
                    waiting.values[i - 1] = waiting.values[i];
                }
                --waiting.count;
                forgotten_.fetch_add(1u, std::memory_order_relaxed);
            }
            waiting.values[waiting.count++] = record.normalized;
            waiting.expires = now + timeout;
        }
    }

    /// Audio thread: whether a host point of `normalized` for `param` is the echo of a reported
    /// value. True drops the matched value and every older one; false clears what waits for the
    /// parameter (the host's own value supersedes them).
    [[nodiscard]] bool isEcho(std::uint32_t param, float normalized, std::int64_t now) noexcept {
        if (param >= waiting_.size()) {
            return false;
        }
        Waiting& waiting = waiting_[param];
        if (waiting.count == 0) {
            return false;
        }
        if (now > waiting.expires) {
            waiting.count = 0; // the host never echoed them
            return false;
        }
        for (std::uint32_t i = 0; i < waiting.count; ++i) {
            if (waiting.values[i] != normalized) {
                continue;
            }
            const std::uint32_t kept = waiting.count - (i + 1);
            for (std::uint32_t k = 0; k < kept; ++k) {
                waiting.values[k] = waiting.values[i + 1 + k];
            }
            waiting.count = kept;
            echoes_.fetch_add(1u, std::memory_order_relaxed);
            return true;
        }
        waiting.count = 0;
        return false;
    }

    /// Forgets every record. Main thread, while the audio thread is stopped (setActive): the main
    /// thread is then the queue's only user.
    void clear() noexcept {
        if (queue_.has_value()) {
            Sent record{};
            while (queue_->pop(record)) {
            }
        }
        for (Waiting& waiting : waiting_) {
            waiting.count = 0;
        }
    }

    /// Host points recognised as echoes and dropped, since construction.
    [[nodiscard]] std::uint64_t echoes() const noexcept { return echoes_.load(std::memory_order_relaxed); }
    /// Records lost to a full queue, or forgotten from a full parameter, since construction.
    [[nodiscard]] std::uint64_t lost() const noexcept {
        return lost_.load(std::memory_order_relaxed) + forgotten_.load(std::memory_order_relaxed);
    }

private:
    struct Sent {
        std::uint32_t param = 0;
        float normalized = 0.0f;
    };
    struct Waiting {
        std::array<float, kWaitingPerParameter> values{}; ///< oldest first
        std::uint32_t count = 0;
        std::int64_t expires = 0;
    };

    std::optional<rt::SpscQueue<Sent>> queue_;
    std::vector<Waiting> waiting_;
    std::atomic<std::uint64_t> echoes_{0};
    std::atomic<std::uint64_t> lost_{0};
    std::atomic<std::uint64_t> forgotten_{0};
};

} // namespace keel::formats::vst3::detail
