#pragma once

#include <keel/base/memory.hpp>
#include <keel/base/rt_registry.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

// Immutable shared data for realtime use (RS-6). SharedRef is a strong handle whose copies and
// destruction happen only on non-realtime threads (checked); realtime code borrows the raw pointer
// for as long as a handle held elsewhere (the Handoff slot, the retire lane, a Control-side owner)
// keeps the object alive. Reference counts are atomic because Control, Worker and Foreign threads
// may all hold handles.

namespace keel::rt {

template <class T>
class SharedRef {
public:
    SharedRef() noexcept = default;
    ~SharedRef() noexcept { release(); }

    SharedRef(const SharedRef& other) noexcept : block_(other.block_) {
        if (block_ != nullptr) {
            KEEL_EXPECT(!base::rtreg::isCurrentThreadRealtime());
            block_->refs.fetch_add(1, std::memory_order_relaxed);
        }
    }

    SharedRef& operator=(const SharedRef& other) noexcept {
        if (this != &other) {
            SharedRef copy(other);
            std::swap(block_, copy.block_);
        }
        return *this;
    }

    SharedRef(SharedRef&& other) noexcept : block_(std::exchange(other.block_, nullptr)) {}

    SharedRef& operator=(SharedRef&& other) noexcept {
        if (this != &other) {
            release();
            block_ = std::exchange(other.block_, nullptr);
        }
        return *this;
    }

    /// Allocates and constructs the shared object; an empty handle on allocation failure.
    template <class... Args>
    [[nodiscard]] static SharedRef make(const base::NonRealtime& nrt, Args&&... args) noexcept {
        constexpr std::size_t kAlign = alignof(Block) > KEEL_CACHE_LINE_SIZE ? alignof(Block) : KEEL_CACHE_LINE_SIZE;
        void* memory = base::alignedAlloc(nrt, sizeof(Block), kAlign);
        if (memory == nullptr) {
            return SharedRef{};
        }
        return SharedRef(std::construct_at(static_cast<Block*>(memory), std::forward<Args>(args)...));
    }

    [[nodiscard]] T* get() const noexcept KEEL_RT { return block_ != nullptr ? &block_->value : nullptr; }
    [[nodiscard]] T* operator->() const noexcept KEEL_RT { return get(); }
    [[nodiscard]] T& operator*() const noexcept KEEL_RT { return block_->value; }
    explicit operator bool() const noexcept { return block_ != nullptr; }

    [[nodiscard]] uint32_t useCount() const noexcept {
        return block_ != nullptr ? block_->refs.load(std::memory_order_acquire) : 0;
    }

    void reset() noexcept { release(); }

private:
    struct Block {
        template <class... Args>
        explicit Block(Args&&... args) : refs(1), value(std::forward<Args>(args)...) {}
        std::atomic<uint32_t> refs;
        T value;
    };

    explicit SharedRef(Block* block) noexcept : block_(block) {}

    void release() noexcept {
        if (block_ == nullptr) {
            return;
        }
        KEEL_EXPECT(!base::rtreg::isCurrentThreadRealtime());
        if (block_->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            std::destroy_at(block_);
            base::alignedFree(block_);
        }
        block_ = nullptr;
    }

    Block* block_ = nullptr;
};

} // namespace keel::rt
