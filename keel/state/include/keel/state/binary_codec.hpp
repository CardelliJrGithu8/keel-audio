#pragma once

// Compact binary codec for Tree (docs/architecture/07, part C).
//
// Host session chunks use this format for size; presets on disk use JSON. Both are lossless
// for every Value type, including blobs, non-finite doubles, strings holding arbitrary bytes
// and nested trees, and both preserve key order.
//
// FORMAT (little-endian throughout, version 1)
//
//   header   magic  4 bytes  'K' 'L' 'S' 'T'
//            version  u16    kFormatVersion
//            flags    u16    reserved, must be 0
//            body            the root tree body
//
//   tree body   count u32, then `count` entries of
//                 key    u32 byte length, then that many bytes (never empty)
//                 value  as below
//
//   value       tag u8 (ValueType), then
//                 0 null    nothing
//                 1 bool    u8, 0 or non-zero
//                 2 int     i64, two's complement
//                 3 double  u64 holding the IEEE-754 binary64 bit pattern, so -0.0, the
//                           infinities and every NaN payload survive exactly
//                 4 string  u32 byte length, then that many bytes (any bytes: NUL and
//                           invalid UTF-8 included)
//                 5 blob    u32 byte length, then that many bytes
//                 6 array   u32 element count, then that many values
//                 7 tree    a tree body
//
// The decoder is written for hostile input: it never reads past the buffer, validates every
// declared length and count against what is actually left before reserving anything, caps
// nesting at kMaxNestingDepth so recursion cannot overflow the stack, rejects duplicate and
// empty keys (a Tree cannot represent them, so accepting them would silently drop data) and
// rejects trailing bytes after the root. It returns keel::base::Result and never throws.
//
// Thread role: message thread only. Nothing here is real-time safe.

#include <keel/state/tree.hpp>

#include <keel/base/result.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace keel::state::binary {

/// File signature, also used by readPreset() to tell binary from JSON.
inline constexpr std::array<std::byte, 4> kMagic{std::byte{'K'}, std::byte{'L'}, std::byte{'S'},
                                                 std::byte{'T'}};

/// Version of the byte layout above. A file with a higher version decodes to VersionTooNew.
inline constexpr std::uint16_t kFormatVersion = 1;

/// Bytes before the root tree body: magic + version + flags.
inline constexpr std::size_t kHeaderSize = 8;

/// Encodes `tree`. Never fails: a container deeper than kMaxNestingDepth is written as null,
/// and the (absurd) case of a string, blob or entry count above 2^32-1 is truncated
/// consistently, so the result always decodes.
[[nodiscard]] std::vector<std::byte> encode(const Tree& tree);

/// Decodes a buffer produced by encode(). Errors: Corrupt (truncated, bad magic, bad tag,
/// bad length, duplicate or empty key, trailing bytes, nesting too deep), VersionTooNew
/// (a newer format version) and Unsupported (reserved flags set).
[[nodiscard]] keel::base::Result<Tree> decode(std::span<const std::byte> data);

/// True when `data` starts with kMagic. Cheap sniff for readPreset(); it does not validate
/// anything beyond the signature.
[[nodiscard]] bool looksLikeBinary(std::span<const std::byte> data) noexcept;

}  // namespace keel::state::binary
