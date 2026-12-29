#pragma once

#include <keel/base/assert.hpp>

#include <cstddef>
#include <functional>
#include <new>
#include <type_traits>
#include <utility>

// An owning, move-only callable: the counterpart of FunctionRef for a callable that has to outlive
// the call that received it, such as a job handed to another thread (docs/adr/0050-background-jobs.md).
//
// Storage. A callable of at most kInlineBytes, aligned to at most kInlineAlign, whose move cannot
// throw, lives inside the object. Any other is moved to the heap when the OwnedFunction is built,
// and that is the only allocation an OwnedFunction ever makes: moving one moves the stored callable
// (or the pointer to it) and allocates nothing. The allocation is a nothrow new, and when it fails
// the OwnedFunction is empty, which its bool conversion reports; nothing throws.
//
// The noexcept form, OwnedFunction<R(Args...) noexcept>, accepts only a callable that is noexcept
// when invoked, so a job cannot carry an exception into code built without them. A lambda says so
// after its parameter list: [state](JobContext& job) noexcept { ... }.
//
// Threads: one at a time, like any value. Building one from a callable may allocate, so it is
// non-realtime (on a realtime thread the RT guard reports the allocation in Guarded builds).
// Invoking, moving and destroying allocate nothing themselves but run the callable's own code, and
// invocation goes through a function pointer without KEEL_RT, so none of it is for realtime paths.

namespace keel::base {

template <class Signature>
class OwnedFunction;

namespace detail {

template <class T>
inline constexpr bool isOwnedFunction = false;
template <class Signature>
inline constexpr bool isOwnedFunction<OwnedFunction<Signature>> = true;

/// Storage and dispatch shared by the two forms of OwnedFunction; kNoexcept says which one.
template <bool kNoexcept, class R, class... Args>
class OwnedCallable {
public:
    static constexpr std::size_t kInlineBytes = 48;
    static constexpr std::size_t kInlineAlign = alignof(std::max_align_t);

    OwnedCallable() noexcept = default;
    OwnedCallable(std::nullptr_t) noexcept {} // NOLINT(google-explicit-constructor)

    /// Takes ownership of `callable` (moved or copied in). Empty afterwards only when the callable
    /// needed the heap and the allocation failed. For the noexcept form the callable must be
    /// noexcept when invoked; a lambda that is not does not convert.
    // The first test keeps this constructor out of copying and moving: an OwnedFunction's implicit
    // copy and move constructors call this class's with F = OwnedCallable, and testing
    // is_constructible on the class being declared asks the question it is answering (Clang 18
    // with libstdc++ 13 stops there: "satisfaction of constraint ... depends on itself").
    template <class F>
        requires(!std::is_base_of_v<OwnedCallable, std::remove_cvref_t<F>> &&
                 !isOwnedFunction<std::remove_cvref_t<F>> &&
                 !std::is_same_v<std::remove_cvref_t<F>, std::nullptr_t> &&
                 std::is_constructible_v<std::decay_t<F>, F &&> &&
                 (kNoexcept ? std::is_nothrow_invocable_r_v<R, std::decay_t<F>&, Args...>
                            : std::is_invocable_r_v<R, std::decay_t<F>&, Args...>))
    OwnedCallable(F&& callable) noexcept { // NOLINT(google-explicit-constructor)
        using Stored = std::decay_t<F>;
        if constexpr (storesInline<Stored>()) {
            ::new (static_cast<void*>(storage_)) Stored(std::forward<F>(callable));
            ops_ = &InlineModel<Stored>::kOps;
        } else {
            Stored* heap = new (std::nothrow) Stored(std::forward<F>(callable));
            if (heap != nullptr) {
                ::new (static_cast<void*>(storage_)) Stored*(heap);
                ops_ = &HeapModel<Stored>::kOps;
            }
        }
    }

    OwnedCallable(OwnedCallable&& other) noexcept { takeFrom(other); }
    OwnedCallable& operator=(OwnedCallable&& other) noexcept {
        if (this != &other) {
            reset();
            takeFrom(other);
        }
        return *this;
    }
    OwnedCallable& operator=(std::nullptr_t) noexcept {
        reset();
        return *this;
    }
    OwnedCallable(const OwnedCallable&) = delete;
    OwnedCallable& operator=(const OwnedCallable&) = delete;
    ~OwnedCallable() { reset(); }

    /// True when a callable is held.
    explicit operator bool() const noexcept { return ops_ != nullptr; }
    /// True when the callable lives inside this object rather than on the heap.
    [[nodiscard]] bool isInline() const noexcept { return ops_ != nullptr && ops_->inlineStorage; }

    /// Destroys the held callable now, if any.
    void reset() noexcept {
        if (ops_ != nullptr) {
            const Ops* ops = ops_;
            ops_ = nullptr;
            ops->destroy(storage_);
        }
    }

    /// Invokes the held callable. Calling an empty OwnedFunction is a precondition violation: it is
    /// reported in checked builds and does nothing where R is void or default-constructible.
    R operator()(Args... args) noexcept(kNoexcept) {
        if (ops_ == nullptr) {
            KEEL_EXPECT(ops_ != nullptr);
            if constexpr (std::is_void_v<R>) {
                return;
            } else if constexpr (std::is_default_constructible_v<R>) {
                return R{};
            }
        }
        return ops_->invoke(storage_, std::forward<Args>(args)...);
    }

private:
    using Invoker = R (*)(void* storage, Args&&... args) noexcept(kNoexcept);

    struct Ops {
        Invoker invoke;
        void (*relocate)(void* to, void* from) noexcept; ///< move-constructs into `to`, destroys `from`
        void (*destroy)(void* storage) noexcept;
        bool inlineStorage;
    };

    template <class Stored>
    static constexpr bool storesInline() noexcept {
        return sizeof(Stored) <= kInlineBytes && alignof(Stored) <= kInlineAlign &&
               std::is_nothrow_move_constructible_v<Stored>;
    }

    template <class Stored>
    static R call(Stored& object, Args&&... args) noexcept(kNoexcept) {
        if constexpr (std::is_void_v<R>) {
            static_cast<void>(std::invoke(object, std::forward<Args>(args)...));
        } else {
            return std::invoke(object, std::forward<Args>(args)...);
        }
    }

    template <class Stored>
    struct InlineModel {
        static Stored& object(void* storage) noexcept { return *std::launder(static_cast<Stored*>(storage)); }
        static R invoke(void* storage, Args&&... args) noexcept(kNoexcept) {
            return call(object(storage), std::forward<Args>(args)...);
        }
        static void relocate(void* to, void* from) noexcept {
            Stored& source = object(from);
            ::new (to) Stored(std::move(source));
            source.~Stored();
        }
        static void destroy(void* storage) noexcept { object(storage).~Stored(); }
        static constexpr Ops kOps{&invoke, &relocate, &destroy, true};
    };

    template <class Stored>
    struct HeapModel {
        static Stored*& pointer(void* storage) noexcept {
            return *std::launder(static_cast<Stored**>(storage));
        }
        static R invoke(void* storage, Args&&... args) noexcept(kNoexcept) {
            return call(*pointer(storage), std::forward<Args>(args)...);
        }
        static void relocate(void* to, void* from) noexcept { ::new (to) Stored*(pointer(from)); }
        static void destroy(void* storage) noexcept { delete pointer(storage); }
        static constexpr Ops kOps{&invoke, &relocate, &destroy, false};
    };

    void takeFrom(OwnedCallable& other) noexcept {
        if (other.ops_ != nullptr) {
            other.ops_->relocate(storage_, other.storage_);
            ops_ = other.ops_;
            other.ops_ = nullptr;
        }
    }

    alignas(kInlineAlign) unsigned char storage_[kInlineBytes];
    const Ops* ops_ = nullptr;
};

} // namespace detail

/// A move-only owning callable R(Args...). See the file comment.
template <class R, class... Args>
class OwnedFunction<R(Args...)> : public detail::OwnedCallable<false, R, Args...> {
public:
    using detail::OwnedCallable<false, R, Args...>::OwnedCallable;
    using detail::OwnedCallable<false, R, Args...>::operator=;
};

/// A move-only owning callable R(Args...) that only accepts callables that are noexcept.
template <class R, class... Args>
class OwnedFunction<R(Args...) noexcept> : public detail::OwnedCallable<true, R, Args...> {
public:
    using detail::OwnedCallable<true, R, Args...>::OwnedCallable;
    using detail::OwnedCallable<true, R, Args...>::operator=;
};

} // namespace keel::base
