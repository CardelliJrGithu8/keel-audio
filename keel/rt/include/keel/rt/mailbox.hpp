#pragma once

#include <keel/base/platform.hpp>

#include <atomic>
#include <cstdint>
#include <type_traits>

// Latest-value mailbox (triple buffer) for one writer and one reader. publish() never blocks and
// never waits for the reader; read() returns the newest complete value. Lost intermediate values
// are by design (overwrite-latest policy, RS-4). Threads: one writer, one reader; either may be
// realtime.

namespace keel::rt {

template <class T>
class Mailbox {
    static_assert(std::is_nothrow_copy_assignable_v<T>, "Mailbox values must be nothrow copy assignable");
    static_assert(std::is_nothrow_default_constructible_v<T>, "Mailbox values must be nothrow default constructible");

public:
    Mailbox() noexcept : state_(pack(0, 1, 2, false)) {}

    explicit Mailbox(const T& initial) noexcept : Mailbox() {
        slots_[0] = initial;
        slots_[1] = initial;
        slots_[2] = initial;
    }

    Mailbox(const Mailbox&) = delete;
    Mailbox& operator=(const Mailbox&) = delete;

    /// Writer: stores a new value and marks it as pending for the reader.
    void publish(const T& value) noexcept {
        uint32_t state = state_.load(std::memory_order_acquire);
        slots_[back(state)] = value;
        for (;;) {
            const uint32_t next = pack(middle(state), back(state), front(state), true);
            if (state_.compare_exchange_weak(state, next, std::memory_order_acq_rel)) {
                return;
            }
            // The reader swapped front and middle; back is untouched, so the written slot is still ours.
        }
    }

    /// Reader: copies the newest value into out; returns true when it is newer than the last read.
    [[nodiscard]] bool read(T& out) noexcept {
        const bool fresh = refresh();
        out = slots_[front(state_.load(std::memory_order_acquire))];
        return fresh;
    }

    /// Reader: reference to the newest value (valid until the next read or latest call).
    [[nodiscard]] const T& latest() noexcept {
        refresh();
        return slots_[front(state_.load(std::memory_order_acquire))];
    }

    /// Reader: whether a value newer than the last read is pending.
    [[nodiscard]] bool hasNew() const noexcept { return dirty(state_.load(std::memory_order_acquire)); }

private:
    bool refresh() noexcept {
        uint32_t state = state_.load(std::memory_order_acquire);
        while (dirty(state)) {
            const uint32_t next = pack(back(state), front(state), middle(state), false);
            if (state_.compare_exchange_weak(state, next, std::memory_order_acq_rel)) {
                return true;
            }
        }
        return false;
    }

    static constexpr uint32_t pack(uint32_t backIndex, uint32_t middleIndex, uint32_t frontIndex, bool dirtyFlag) noexcept {
        return backIndex | (middleIndex << 2) | (frontIndex << 4) | (dirtyFlag ? 0x40u : 0u);
    }
    static constexpr uint32_t back(uint32_t state) noexcept { return state & 3u; }
    static constexpr uint32_t middle(uint32_t state) noexcept { return (state >> 2) & 3u; }
    static constexpr uint32_t front(uint32_t state) noexcept { return (state >> 4) & 3u; }
    static constexpr bool dirty(uint32_t state) noexcept { return (state & 0x40u) != 0; }

    T slots_[3]{};
    alignas(KEEL_CACHE_LINE_SIZE) std::atomic<uint32_t> state_;
};

} // namespace keel::rt
