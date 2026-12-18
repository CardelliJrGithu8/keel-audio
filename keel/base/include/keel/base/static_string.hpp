#pragma once

#include <keel/base/platform.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

// Fixed-capacity string with realtime-safe append and number formatting (no library calls,
// no allocation). Appends that do not fit are truncated and reported by a false return value.

namespace keel::base {

template <std::size_t N>
class StaticString {
    static_assert(N > 0, "StaticString capacity must be positive");

public:
    static constexpr std::size_t kCapacity = N;

    constexpr StaticString() noexcept : buffer_{} {}
    constexpr StaticString(std::string_view text) noexcept : buffer_{} { set(text); } // NOLINT
    constexpr StaticString(const char* text) noexcept : StaticString(std::string_view{text}) {} // NOLINT

    constexpr bool set(std::string_view text) noexcept {
        size_ = 0;
        buffer_[0] = '\0';
        return append(text);
    }

    constexpr bool append(std::string_view text) noexcept {
        const std::size_t room = N - size_;
        const std::size_t count = text.size() < room ? text.size() : room;
        for (std::size_t i = 0; i < count; ++i) {
            buffer_[size_ + i] = text[i];
        }
        size_ += count;
        buffer_[size_] = '\0';
        return count == text.size();
    }

    constexpr bool append(char character) noexcept {
        if (size_ == N) {
            return false;
        }
        buffer_[size_++] = character;
        buffer_[size_] = '\0';
        return true;
    }

    constexpr bool appendUint(uint64_t value) noexcept {
        char digits[20];
        const std::size_t count = formatUnsigned(value, digits);
        return append(std::string_view{digits, count});
    }

    constexpr bool appendInt(int64_t value) noexcept {
        if (value < 0) {
            const uint64_t magnitude = uint64_t{0} - static_cast<uint64_t>(value);
            return append('-') && appendUint(magnitude);
        }
        return appendUint(static_cast<uint64_t>(value));
    }

    /// Fixed-point formatting with `decimals` fractional digits (0..9). Values beyond 2^53 lose
    /// precision; NaN and infinities are written as text. A magnitude of 9e15 or more is written as
    /// a whole number, without the decimals.
    bool appendFixed(double value, unsigned decimals = 3) noexcept {
        if (std::isnan(value)) {
            return append("nan");
        }
        if (std::isinf(value)) {
            return append(value < 0 ? "-inf" : "inf");
        }
        if (decimals > 9) {
            decimals = 9;
        }
        uint64_t scale = 1;
        for (unsigned i = 0; i < decimals; ++i) {
            scale *= 10;
        }
        const bool negative = value < 0;
        const double magnitude = negative ? -value : value;
        if (magnitude >= 9.0e15) {
            return (negative ? append('-') : true) && appendUint(static_cast<uint64_t>(magnitude));
        }
        // The whole part and the fraction are converted apart. Scaled together they pass 2^64 well
        // inside the range above once there are more than three decimals - 2e10 with nine, 5e15 with
        // four - and converting a double that large to an integer is undefined; on x86 the digits were
        // those of 2^63 (found by reading, 2026-11-11). The fraction is below one, so its scaled value
        // is at most `scale`, which is the carry.
        uint64_t whole = static_cast<uint64_t>(magnitude);
        uint64_t fraction = static_cast<uint64_t>((magnitude - static_cast<double>(whole)) * static_cast<double>(scale) + 0.5);
        if (fraction >= scale) {
            fraction -= scale;
            ++whole;
        }
        bool ok = true;
        if (negative && (whole != 0 || fraction != 0)) {
            ok = append('-') && ok;
        }
        ok = appendUint(whole) && ok;
        if (decimals > 0) {
            ok = append('.') && ok;
            char digits[20];
            const std::size_t count = formatUnsigned(fraction, digits);
            for (std::size_t i = count; i < decimals; ++i) {
                ok = append('0') && ok;
            }
            ok = append(std::string_view{digits, count}) && ok;
        }
        return ok;
    }

    constexpr void clear() noexcept {
        size_ = 0;
        buffer_[0] = '\0';
    }

    [[nodiscard]] constexpr std::string_view view() const noexcept { return {buffer_, size_}; }
    [[nodiscard]] constexpr const char* c_str() const noexcept { return buffer_; }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return size_; }
    [[nodiscard]] constexpr bool empty() const noexcept { return size_ == 0; }
    [[nodiscard]] constexpr bool full() const noexcept { return size_ == N; }
    [[nodiscard]] static constexpr std::size_t capacity() noexcept { return N; }

    constexpr operator std::string_view() const noexcept { return view(); } // NOLINT

    [[nodiscard]] constexpr bool operator==(std::string_view other) const noexcept { return view() == other; }

private:
    static constexpr std::size_t formatUnsigned(uint64_t value, char* out) noexcept {
        char reversed[20];
        std::size_t count = 0;
        do {
            reversed[count++] = static_cast<char>('0' + static_cast<int>(value % 10));
            value /= 10;
        } while (value != 0);
        for (std::size_t i = 0; i < count; ++i) {
            out[i] = reversed[count - 1 - i];
        }
        return count;
    }

    char buffer_[N + 1];
    std::size_t size_ = 0;
};

} // namespace keel::base
