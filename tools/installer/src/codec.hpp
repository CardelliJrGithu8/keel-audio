#pragma once

#include "text.hpp"

#include <cstdint>
#include <span>
#include <vector>

// Hashing and compression for the installer, through what Windows itself provides: SHA-256 from CNG
// (bcrypt) and LZMS from the Compression API (cabinet). No third-party code runs inside a Setup program
// or its uninstaller (docs/INSTALLER.md §3).

namespace keel::installer {

/// SHA-256, incrementally.
class Sha256 {
public:
    Sha256() noexcept;
    ~Sha256();
    Sha256(const Sha256&) = delete;
    Sha256& operator=(const Sha256&) = delete;

    [[nodiscard]] bool ok() const noexcept { return hash_ != nullptr; }
    [[nodiscard]] bool update(std::span<const std::uint8_t> bytes) noexcept;
    [[nodiscard]] bool finish(Digest& digest) noexcept;

private:
    void* algorithm_ = nullptr; ///< BCRYPT_ALG_HANDLE
    void* hash_ = nullptr;      ///< BCRYPT_HASH_HANDLE
};

[[nodiscard]] bool sha256(std::span<const std::uint8_t> bytes, Digest& digest) noexcept;

/// LZMS in the Compression API's buffer mode, whose stream records the decompressed size itself.
[[nodiscard]] Outcome compress(std::span<const std::uint8_t> input, std::vector<std::uint8_t>& output);
/// Expands `input` into exactly `size` bytes; anything else is damage.
[[nodiscard]] Outcome decompress(std::span<const std::uint8_t> input, std::uint64_t size, std::vector<std::uint8_t>& output);

} // namespace keel::installer
