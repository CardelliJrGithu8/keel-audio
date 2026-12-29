#pragma once

#include <keel/base/memory.hpp>

#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>

// Vector whose capacity is fixed at construction (allocating, NonRealtime). All later operations
// are realtime-safe; insertion fails instead of growing. Move-only.

namespace keel::base {

template <class T>
class BoundedVector {
public:
    using value_type = T;
    using size_type = uint32_t;
    using iterator = T*;
    using const_iterator = const T*;

    BoundedVector() noexcept = default;

    BoundedVector(const NonRealtime& nrt, uint32_t capacity) noexcept {
        if (capacity == 0) {
            return;
        }
        constexpr std::size_t kAlign = alignof(T) > 16 ? alignof(T) : 16;
        data_ = static_cast<T*>(alignedAlloc(nrt, sizeof(T) * capacity, kAlign));
        capacity_ = data_ != nullptr ? capacity : 0;
    }

    ~BoundedVector() noexcept {
        clear();
        alignedFree(data_);
    }

    BoundedVector(const BoundedVector&) = delete;
    BoundedVector& operator=(const BoundedVector&) = delete;

    BoundedVector(BoundedVector&& other) noexcept
        : data_(std::exchange(other.data_, nullptr)), size_(std::exchange(other.size_, 0)),
          capacity_(std::exchange(other.capacity_, 0)) {}

    BoundedVector& operator=(BoundedVector&& other) noexcept {
        if (this != &other) {
            clear();
            alignedFree(data_);
            data_ = std::exchange(other.data_, nullptr);
            size_ = std::exchange(other.size_, 0);
            capacity_ = std::exchange(other.capacity_, 0);
        }
        return *this;
    }

    [[nodiscard]] bool pushBack(const T& value) noexcept(std::is_nothrow_copy_constructible_v<T>) {
        if (size_ == capacity_) {
            return false;
        }
        std::construct_at(data_ + size_, value);
        ++size_;
        return true;
    }

    [[nodiscard]] bool pushBack(T&& value) noexcept(std::is_nothrow_move_constructible_v<T>) {
        if (size_ == capacity_) {
            return false;
        }
        std::construct_at(data_ + size_, std::move(value));
        ++size_;
        return true;
    }

    template <class... Args>
    [[nodiscard]] T* emplaceBack(Args&&... args) noexcept(std::is_nothrow_constructible_v<T, Args...>) {
        if (size_ == capacity_) {
            return nullptr;
        }
        T* element = std::construct_at(data_ + size_, std::forward<Args>(args)...);
        ++size_;
        return element;
    }

    void popBack() noexcept {
        KEEL_EXPECT(size_ > 0);
        if (size_ == 0) {
            return;
        }
        --size_;
        std::destroy_at(data_ + size_);
    }

    void clear() noexcept {
        if (data_ != nullptr) {
            std::destroy(data_, data_ + size_);
        }
        size_ = 0;
    }

    /// Resizes within capacity; growing requires a default-constructible T.
    [[nodiscard]] bool resize(uint32_t count) noexcept {
        if (count > capacity_) {
            return false;
        }
        if constexpr (std::is_default_constructible_v<T>) {
            while (size_ < count) {
                std::construct_at(data_ + size_);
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

    void eraseUnordered(uint32_t index) noexcept {
        KEEL_EXPECT(index < size_);
        if (index >= size_) {
            return;
        }
        if (index != size_ - 1) {
            data_[index] = std::move(data_[size_ - 1]);
        }
        popBack();
    }

    [[nodiscard]] T& operator[](uint32_t index) noexcept {
        KEEL_EXPECT(index < size_);
        return data_[index];
    }
    [[nodiscard]] const T& operator[](uint32_t index) const noexcept {
        KEEL_EXPECT(index < size_);
        return data_[index];
    }
    [[nodiscard]] T& front() noexcept { return (*this)[0]; }
    [[nodiscard]] T& back() noexcept { return (*this)[size_ - 1]; }
    [[nodiscard]] const T& front() const noexcept { return (*this)[0]; }
    [[nodiscard]] const T& back() const noexcept { return (*this)[size_ - 1]; }

    [[nodiscard]] T* data() noexcept { return data_; }
    [[nodiscard]] const T* data() const noexcept { return data_; }
    [[nodiscard]] iterator begin() noexcept { return data_; }
    [[nodiscard]] iterator end() noexcept { return data_ + size_; }
    [[nodiscard]] const_iterator begin() const noexcept { return data_; }
    [[nodiscard]] const_iterator end() const noexcept { return data_ + size_; }

    [[nodiscard]] uint32_t size() const noexcept { return size_; }
    [[nodiscard]] uint32_t capacity() const noexcept { return capacity_; }
    [[nodiscard]] bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] bool full() const noexcept { return size_ == capacity_; }
    [[nodiscard]] bool valid() const noexcept { return data_ != nullptr; }

private:
    T* data_ = nullptr;
    uint32_t size_ = 0;
    uint32_t capacity_ = 0;
};

} // namespace keel::base
