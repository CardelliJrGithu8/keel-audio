#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

// A read cursor over untrusted bytes, shared by the container parsers (docs/AUDIO_FILES.md).
// Every read is bounds-checked and reports whether it happened; nothing is read past the end and
// no read ever reaches outside the span it was given. Both byte orders are here because RIFF is
// little-endian and AIFF is big-endian. Threads: none of its own; a cursor belongs to its caller.

namespace keel::audiofile::detail {

/// Four ASCII characters as one word, most significant byte first, so that a chunk tag compares as
/// an integer: fourcc("RIFF") == cursor's tag().
[[nodiscard]] constexpr std::uint32_t fourcc(const char (&text)[5]) noexcept {
    return (static_cast<std::uint32_t>(static_cast<unsigned char>(text[0])) << 24) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(text[1])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(text[2])) << 8) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(text[3]));
}

class Cursor {
public:
    explicit Cursor(std::span<const std::byte> bytes) noexcept : bytes_(bytes) {}

    [[nodiscard]] std::size_t position() const noexcept { return at_; }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
    [[nodiscard]] std::size_t remaining() const noexcept { return bytes_.size() - at_; }
    [[nodiscard]] bool empty() const noexcept { return at_ >= bytes_.size(); }

    /// Moves to an absolute offset; false (and no move) past the end.
    [[nodiscard]] bool seek(std::uint64_t offset) noexcept {
        if (offset > bytes_.size()) {
            return false;
        }
        at_ = static_cast<std::size_t>(offset);
        return true;
    }
    /// Steps forward; false (and no move) when there is not that much left.
    [[nodiscard]] bool skip(std::uint64_t count) noexcept { return seek(static_cast<std::uint64_t>(at_) + count); }

    /// Hands out a view of the next `count` bytes and steps past them; false when there are fewer,
    /// and then `out` is left empty.
    [[nodiscard]] bool take(std::uint64_t count, std::span<const std::byte>& out) noexcept {
        if (count > remaining()) {
            out = {};
            return false;
        }
        out = bytes_.subspan(at_, static_cast<std::size_t>(count));
        at_ += static_cast<std::size_t>(count);
        return true;
    }

    [[nodiscard]] bool u8(std::uint8_t& out) noexcept {
        if (remaining() < 1) {
            return false;
        }
        out = static_cast<std::uint8_t>(bytes_[at_]);
        ++at_;
        return true;
    }

    [[nodiscard]] bool u16le(std::uint16_t& out) noexcept { return little(out); }
    [[nodiscard]] bool u32le(std::uint32_t& out) noexcept { return little(out); }
    [[nodiscard]] bool u64le(std::uint64_t& out) noexcept { return little(out); }
    [[nodiscard]] bool u16be(std::uint16_t& out) noexcept { return big(out); }
    [[nodiscard]] bool u32be(std::uint32_t& out) noexcept { return big(out); }
    [[nodiscard]] bool u64be(std::uint64_t& out) noexcept { return big(out); }

    /// A four-character chunk tag, comparable with fourcc().
    [[nodiscard]] bool tag(std::uint32_t& out) noexcept { return u32be(out); }

    /// The 80-bit IEEE 754 extended number AIFF spells its sample rate with, as a double. Values
    /// that are not a finite positive rate come back as zero, which every caller refuses.
    [[nodiscard]] bool extended80(double& out) noexcept;

private:
    template <class T>
    [[nodiscard]] bool little(T& out) noexcept {
        constexpr std::size_t kBytes = sizeof(T);
        if (remaining() < kBytes) {
            return false;
        }
        T value = 0;
        for (std::size_t i = 0; i < kBytes; ++i) {
            value = static_cast<T>(value | (static_cast<T>(static_cast<std::uint8_t>(bytes_[at_ + i])) << (8 * i)));
        }
        at_ += kBytes;
        out = value;
        return true;
    }

    template <class T>
    [[nodiscard]] bool big(T& out) noexcept {
        constexpr std::size_t kBytes = sizeof(T);
        if (remaining() < kBytes) {
            return false;
        }
        T value = 0;
        for (std::size_t i = 0; i < kBytes; ++i) {
            value = static_cast<T>((value << 8) | static_cast<T>(static_cast<std::uint8_t>(bytes_[at_ + i])));
        }
        at_ += kBytes;
        out = value;
        return true;
    }

    std::span<const std::byte> bytes_;
    std::size_t at_ = 0;
};

} // namespace keel::audiofile::detail
