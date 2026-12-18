#pragma once

#include <keel/base/assert.hpp>

#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

// Error handling without exceptions (docs/adr/0015-error-handling.md).
// Error carries a domain, a code and a pointer to a static message; it never allocates and is
// realtime-safe to construct, copy and inspect. Result<T> holds either a value or an Error.

namespace keel::base {

enum class Domain : uint16_t {
    None = 0,
    Base,
    Rt,
    Simd,
    Audio,
    Events,
    State,
    Dsp,
    Params,
    Processor,
    Render,
    Graph,
    Mod,
    Voices,
    Grains,
    Spectral,
    Conv,
    Ui,
    Formats,
    Devices,
    App,
    Testing,
};

/// Codes of Domain::Base.
enum class BaseError : uint32_t {
    Unknown = 1,
    OutOfMemory,
    InvalidArgument,
    Unsupported,
    SystemCall,
    NotFound,
    AlreadyExists,
    Busy,
    Capacity,
    Io,
    NotPrepared,   ///< operation needs a prepared object
    Corrupt,       ///< untrusted input failed validation
    VersionTooNew, ///< persisted data from a newer schema
    Timeout,       ///< a wait reached its deadline before what it waited for happened
    WrongThread,   ///< refused on the calling thread: a realtime one, or one that would wait for itself
};

struct Error {
    Domain domain = Domain::None;
    uint32_t code = 0;
    const char* message = ""; ///< Points to static storage; never owned.

    [[nodiscard]] constexpr bool isSet() const noexcept { return domain != Domain::None; }
    /// True for a base-domain error with the given code.
    [[nodiscard]] constexpr bool is(BaseError baseCode) const noexcept {
        return domain == Domain::Base && code == static_cast<uint32_t>(baseCode);
    }
};

[[nodiscard]] constexpr Error makeError(Domain domain, uint32_t code, const char* message) noexcept {
    return Error{domain, code, message};
}

[[nodiscard]] constexpr Error baseError(BaseError code, const char* message) noexcept {
    return Error{Domain::Base, static_cast<uint32_t>(code), message};
}

/// Success-or-error without a value.
class [[nodiscard]] Status {
public:
    constexpr Status() noexcept = default;
    constexpr Status(Error error) noexcept : error_(error) {} // NOLINT(google-explicit-constructor)

    [[nodiscard]] static constexpr Status success() noexcept { return Status{}; }

    [[nodiscard]] constexpr bool ok() const noexcept { return !error_.isSet(); }
    constexpr explicit operator bool() const noexcept { return ok(); }
    [[nodiscard]] constexpr const Error& error() const noexcept { return error_; }

private:
    Error error_{};
};

/// A value or an error.
template <class T>
class [[nodiscard]] Result {
    static_assert(!std::is_reference_v<T>, "Result<T&> is not supported; use a pointer");
    static_assert(!std::is_same_v<std::remove_cv_t<T>, Error>, "Result<Error> is ambiguous; use Status");

public:
    Result(T value) noexcept(std::is_nothrow_move_constructible_v<T>) // NOLINT(google-explicit-constructor)
        : value_(std::move(value)) {}
    Result(Error error) noexcept : error_(error) { KEEL_EXPECT(error.isSet()); } // NOLINT

    [[nodiscard]] bool ok() const noexcept { return value_.has_value(); }
    explicit operator bool() const noexcept { return ok(); }

    [[nodiscard]] T& value() & noexcept {
        KEEL_EXPECT(ok());
        return *value_;
    }
    [[nodiscard]] const T& value() const& noexcept {
        KEEL_EXPECT(ok());
        return *value_;
    }
    [[nodiscard]] T&& value() && noexcept {
        KEEL_EXPECT(ok());
        return std::move(*value_);
    }
    [[nodiscard]] T valueOr(T fallback) const& noexcept(std::is_nothrow_copy_constructible_v<T>) {
        return ok() ? *value_ : std::move(fallback);
    }
    [[nodiscard]] const Error& error() const noexcept { return error_; }
    [[nodiscard]] Status status() const noexcept { return ok() ? Status{} : Status{error_}; }

private:
    std::optional<T> value_;
    Error error_{};
};

} // namespace keel::base

/// Propagates an error from a Status or Result expression out of a function returning Status or Result.
#define KEEL_TRY(expr)                                                                                       \
    do {                                                                                                     \
        if (auto&& keelTryResult = (expr); !keelTryResult.ok()) {                                            \
            return keelTryResult.error();                                                                    \
        }                                                                                                    \
    } while (false)
