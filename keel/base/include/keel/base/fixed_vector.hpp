#pragma once

#include <keel/base/assert.hpp>

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

// Vector with inline storage for at most N elements. Never allocates; every operation is
// realtime-safe. Insertion returns false / nullptr when full instead of growing.

namespace keel::base {

template <class T, uint32_t N>
class FixedVector {
    static_assert(N > 0, "FixedVector capacity must be positive");

public:
    using value_type = T;
    using size_type = uint32_t;
    using iterator = T*;
    using const_iterator = const T*;

    FixedVector() noexcept = default;

    FixedVector(std::initializer_list<T> init) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        KEEL_EXPECT(init.size() <= N);
        for (const T& value : init) {
            if (!pushBack(value)) {
                break;
            }
        }
    }

    ~FixedVector() noexcept { clear(); }

    FixedVector(const FixedVector& other) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        for (const T& value : other) {
            static_cast<void>(pushBack(value));
        }
    }

    FixedVector(FixedVector&& other) noexcept(std::is_nothrow_move_constructible_v<T>) {
        for (T& value : other) {
            static_cast<void>(pushBack(std::move(value)));
        }
        other.clear();
    }

    FixedVector& operator=(const FixedVector& other) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        if (this != &other) {
            if constexpr (std::is_trivially_copyable_v<T>) {
                // One loop over local pointers and a local count. pushBack stores each element and then
                // its size_, and MSVC, which assumes the element's store may alias size_, reloads it every
                // time: that loop was half the cost of publishing a parameter snapshot at the table cap
                // (keel_params_bench, 2026-10-03). An element left beyond the new size is trivially
                // destructible, so nothing is owed to it.
                const uint32_t count = other.size_;
                T* const to = data();
                const T* const from = other.data();
                for (uint32_t i = 0; i < count; ++i) {
                    std::construct_at(to + i, from[i]);
                }
                size_ = count;
            } else {
                clear();
                for (const T& value : other) {
                    static_cast<void>(pushBack(value));
                }
            }
        }
        return *this;
    }

    FixedVector& operator=(FixedVector&& other) noexcept(std::is_nothrow_move_constructible_v<T>) {
        if (this != &other) {
            clear();
            for (T& value : other) {
                static_cast<void>(pushBack(std::move(value)));
            }
            other.clear();
        }
        return *this;
    }

    [[nodiscard]] bool pushBack(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        if (size_ == N) {
            return false;
        }
        std::construct_at(data() + size_, value);
        ++size_;
        return true;
    }

    [[nodiscard]] bool pushBack(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        if (size_ == N) {
            return false;
        }
        std::construct_at(data() + size_, std::move(value));
        ++size_;
        return true;
    }

    /// Constructs in place; returns the element or nullptr when full.
    template <class... Args>
    [[nodiscard]] T* emplaceBack(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        if (size_ == N) {
            return nullptr;
        }
        T* element = std::construct_at(data() + size_, std::forward<Args>(args)...);
        ++size_;
        return element;
    }

    void popBack() noexcept {
        KEEL_EXPECT(size_ > 0);
        if (size_ == 0) {
            return;
        }
        --size_;
        std::destroy_at(data() + size_);
    }

    void clear() noexcept {
        std::destroy(data(), data() + size_);
        size_ = 0;
    }

    /// Resizes within capacity; growing requires a default-constructible T. Returns false when
    /// count exceeds N (or exceeds size() for types without a default constructor).
    [[nodiscard]] bool resize(uint32_t count) noexcept {
        if (count > N) {
            return false;
        }
        if constexpr (std::is_default_constructible_v<T>) {
            while (size_ < count) {
                std::construct_at(data() + size_);
                ++size_;
            }
        } else {
            if (count > size_) {
                return false;
            }
        }
        while (size_ > count) {
            popBack();
        }
        return true;
    }

    /// Removes the element at index by moving the last element into its place (O(1), reorders).
    void eraseUnordered(uint32_t index) noexcept {
        KEEL_EXPECT(index < size_);
        if (index >= size_) {
            return;
        }
        if (index != size_ - 1) {
            data()[index] = std::move(data()[size_ - 1]);
        }
        popBack();
    }

    /// Removes the element at index preserving order (O(n)).
    void erase(uint32_t index) noexcept {
        KEEL_EXPECT(index < size_);
        if (index >= size_) {
            return;
        }
        for (uint32_t i = index; i + 1 < size_; ++i) {
            data()[i] = std::move(data()[i + 1]);
        }
        popBack();
    }

    [[nodiscard]] T& operator[](uint32_t index) noexcept {
        KEEL_EXPECT(index < size_);
        return data()[index];
    }
    [[nodiscard]] const T& operator[](uint32_t index) const noexcept {
        KEEL_EXPECT(index < size_);
        return data()[index];
    }
    [[nodiscard]] T& front() noexcept { return (*this)[0]; }
    [[nodiscard]] const T& front() const noexcept { return (*this)[0]; }
    [[nodiscard]] T& back() noexcept { return (*this)[size_ - 1]; }
    [[nodiscard]] const T& back() const noexcept { return (*this)[size_ - 1]; }

    [[nodiscard]] T* data() noexcept { return std::launder(reinterpret_cast<T*>(storage_)); }
    [[nodiscard]] const T* data() const noexcept {
        return std::launder(reinterpret_cast<const T*>(storage_));
    }
    [[nodiscard]] iterator begin() noexcept { return data(); }
    [[nodiscard]] iterator end() noexcept { return data() + size_; }
    [[nodiscard]] const_iterator begin() const noexcept { return data(); }
    [[nodiscard]] const_iterator end() const noexcept { return data() + size_; }

    [[nodiscard]] uint32_t size() const noexcept { return size_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] bool full() const noexcept { return size_ == N; }
    [[nodiscard]] static constexpr uint32_t capacity() noexcept { return N; }

private:
    alignas(T) unsigned char storage_[sizeof(T) * N];
    uint32_t size_ = 0;
};

} // namespace keel::base
