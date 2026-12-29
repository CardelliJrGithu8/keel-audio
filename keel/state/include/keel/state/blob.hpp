#pragma once

// Owning byte array: the `blob` alternative of state::Value (docs/architecture/07,
// part C; docs/architecture/02, "state module").
//
// Thread role: message thread only. Blob owns heap memory, so constructing, copying,
// assigning and destroying one allocates or frees. NOTHING in the state module is
// real-time safe and nothing in it may be called from process() (document 04).

#include <cstddef>
#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

namespace keel::state {

/// Immutable-by-convention byte string with value semantics.
///
/// Used for anything that is not text: embedded samples, opaque host chunks, hashes.
/// Copying is a deep copy; moving is cheap and leaves the source empty. Equality compares
/// the bytes, so two blobs of equal content are equal regardless of capacity.
///
/// Allocation: on construction, copy, assign() and resize(). Never real-time safe.
class Blob {
public:
    Blob() = default;

    /// Copies `bytes`. An empty span yields an empty blob and allocates nothing.
    explicit Blob(std::span<const std::byte> bytes) : bytes_(bytes.begin(), bytes.end()) {}

    /// Copies `size` bytes from `data`. `data` may be null only when `size` is zero.
    Blob(const std::byte* data, std::size_t size) : bytes_(data, data + size) {}

    /// Adopts an existing buffer without copying.
    explicit Blob(std::vector<std::byte>&& bytes) noexcept : bytes_(std::move(bytes)) {}

    /// Convenience for tests and literals: `Blob::of({std::byte{1}, std::byte{2}})`.
    [[nodiscard]] static Blob of(std::initializer_list<std::byte> bytes)
    {
        return Blob(std::vector<std::byte>(bytes));
    }

    [[nodiscard]] const std::byte* data() const noexcept { return bytes_.data(); }
    [[nodiscard]] std::size_t size() const noexcept { return bytes_.size(); }
    [[nodiscard]] bool empty() const noexcept { return bytes_.empty(); }
    [[nodiscard]] std::span<const std::byte> bytes() const noexcept
    {
        return std::span<const std::byte>(bytes_.data(), bytes_.size());
    }

    /// Replaces the contents with a copy of `bytes`.
    void assign(std::span<const std::byte> bytes) { bytes_.assign(bytes.begin(), bytes.end()); }

    /// Drops the contents; capacity is released.
    void clear() noexcept { bytes_.clear(); }

    /// Content equality. `!=` comes from the defaulted comparison (C++20).
    [[nodiscard]] bool operator==(const Blob&) const = default;

private:
    std::vector<std::byte> bytes_;
};

}  // namespace keel::state
