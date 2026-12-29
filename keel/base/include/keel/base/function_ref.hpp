#pragma once

#include <keel/base/platform.hpp>

#include <functional>
#include <memory>
#include <type_traits>
#include <utility>

// Non-owning callable reference: two words, trivially copyable, no allocation, no virtual
// dispatch. The framework's replacement for std::function in every signature that receives a
// callback for the duration of one call (docs/CODING_STANDARD.md §5).
//
// Lifetime: a FunctionRef stores the address of the callable it was built from, so it is valid
// only while that callable lives. Pass it down a call chain; never store it in a member.
//
// Threads: any. Allocation: none. Invocation is realtime-safe when the referenced callable is.

namespace keel::base {

template <class Signature>
class FunctionRef;

namespace detail {

template <class F>
inline constexpr bool isFunctionLike = std::is_function_v<std::remove_pointer_t<std::remove_cvref_t<F>>>;

} // namespace detail

template <class R, class... Args>
class FunctionRef<R(Args...)> {
public:
    using FunctionPointer = R (*)(Args...);

    /// References any callable object invocable as R(Args...) through an lvalue. Constrained so
    /// that copying a FunctionRef never routes through this constructor.
    template <class F>
        requires(!std::is_same_v<std::remove_cvref_t<F>, FunctionRef> && !detail::isFunctionLike<F> &&
                 std::is_invocable_r_v<R, F&, Args...>)
    FunctionRef(F&& callable) noexcept // NOLINT(google-explicit-constructor)
        : invoke_(&invokeObject<std::remove_reference_t<F>>) {
        target_.object = const_cast<void*>(static_cast<const void*>(std::addressof(callable)));
    }

    /// References a plain function by value of its pointer; nothing can dangle. The signature
    /// must match exactly; wrap a different one in a lambda.
    FunctionRef(FunctionPointer function) noexcept // NOLINT(google-explicit-constructor)
        : invoke_(&invokeFunction) {
        target_.function = function;
    }

    R operator()(Args... args) const { return invoke_(target_, std::forward<Args>(args)...); }

private:
    union Target {
        void* object;
        FunctionPointer function;
    };
    using Invoker = R (*)(Target, Args...);

    template <class Object>
    static R invokeObject(Target target, Args... args) {
        Object& object = *static_cast<Object*>(target.object);
        if constexpr (std::is_void_v<R>) {
            std::invoke(object, std::forward<Args>(args)...);
        } else {
            return std::invoke(object, std::forward<Args>(args)...);
        }
    }

    static R invokeFunction(Target target, Args... args) { return target.function(std::forward<Args>(args)...); }

    Target target_{};
    Invoker invoke_;
};

} // namespace keel::base
