#pragma once

#include <keel/base/platform.hpp>

#include <atomic>

// Lock-free scalar shared between threads (parameter base values, flags). Only types whose
// atomic is always lock-free are accepted (RS-4).

namespace keel::rt {

template <class T>
class AtomicValue {
    static_assert(std::atomic<T>::is_always_lock_free, "AtomicValue requires an always-lock-free atomic");

public:
    constexpr AtomicValue() noexcept : value_(T{}) {}
    constexpr explicit AtomicValue(T initial) noexcept : value_(initial) {}
    AtomicValue(const AtomicValue&) = delete;
    AtomicValue& operator=(const AtomicValue&) = delete;

    [[nodiscard]] T load() const noexcept KEEL_RT { return value_.load(std::memory_order_acquire); }
    [[nodiscard]] T loadRelaxed() const noexcept KEEL_RT { return value_.load(std::memory_order_relaxed); }
    void store(T value) noexcept KEEL_RT { value_.store(value, std::memory_order_release); }
    [[nodiscard]] T exchange(T value) noexcept KEEL_RT { return value_.exchange(value, std::memory_order_acq_rel); }

private:
    std::atomic<T> value_;
};

} // namespace keel::rt
