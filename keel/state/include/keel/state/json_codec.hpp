#pragma once

// JSON codec for Tree: the canonical, human-readable, diffable preset format
// (docs/architecture/07, part C, Rules).
//
// It is a LOSSLESS round trip for every Value type, which plain JSON is not: JSON has no
// byte-string type, no way to spell NaN or -0.0, and no distinction between an integer and
// a whole-numbered float. Four tagged one-key objects close those gaps.
//
// ENCODING
//
//   null      null
//   bool      true / false
//   int64     a JSON integer literal, never with a fraction or exponent: 42, -9007199254740993.
//             Written exactly, so values beyond 2^53 survive; it is the *literal shape* that
//             says "integer", not the magnitude.
//   double    a JSON number literal that ALWAYS carries a fraction or an exponent, so a
//             whole-numbered double reads back as a double: 1.0, 0.5, 1e+300.
//             The values JSON cannot spell are tagged instead:
//                 {"$double": "nan"} {"$double": "inf"} {"$double": "-inf"} {"$double": "-0"}
//             A tagged form holding a plain number ({"$double": 1.5}) is also accepted on
//             decode, for hand-written files.
//   string    a JSON string. Control characters and U+0000 are escaped by the serializer, so
//             embedded NULs, quotes and newlines round trip. A string that is NOT valid
//             UTF-8 (state strings may hold arbitrary bytes) is tagged instead:
//                 {"$str8": "<base64 of the raw bytes>"}
//   blob      {"$blob": "<base64>"}, standard alphabet (A-Z a-z 0-9 + /) with '=' padding.
//   array     a JSON array.
//   tree      a JSON object, keys in insertion order. A tree that itself uses a key starting
//             with '$' would collide with the tags above, so it is wrapped:
//                 {"$tree": { ...the real entries, taken literally... }}
//             Decoders treat a one-key object named $tree/$blob/$double/$str8 (with a payload
//             of the right kind) as a tag and every other object as a tree.
//
// DECODING a JSON number: a literal with a '.', 'e' or 'E' becomes a double, anything else
// becomes an int64. An unsigned literal above INT64_MAX becomes a double (lossy, but this
// codec never writes one). That rule is the one place where an outside tool can change
// meaning: an editor that rewrites `1.0` as `1` turns a double into an int. Keys are
// expected to be valid UTF-8; a key that is not is written with U+FFFD replacements (the
// binary codec preserves such keys exactly). A document that repeats a key keeps the LAST
// occurrence, in the place where the key first appeared. That is this decoder's rule, not the
// parser's: yyjson hands over every entry (and its own yyjson_obj_get would return the first),
// and a Tree cannot hold two under one key, so decodeTreeBody overwrites (json_codec.cpp).
//
// Both decoders are written for hostile input: nesting is capped (see kMaxTextDepth and
// kMaxNestingDepth), the JSON library's exceptions are contained inside this module, and
// every failure comes back as keel::base::Result. Nothing here throws.
//
// Thread role: message thread only. Nothing here is real-time safe.

#include <keel/state/tree.hpp>

#include <keel/base/result.hpp>

#include <cstddef>
#include <string>
#include <string_view>

namespace keel::state::json {

/// Tag keys. Public so that tools and tests can spell them without duplicating literals.
inline constexpr std::string_view kBlobTag = "$blob";
inline constexpr std::string_view kDoubleTag = "$double";
inline constexpr std::string_view kBytesTag = "$str8";
inline constexpr std::string_view kTreeTag = "$tree";

/// Maximum bracket nesting accepted in the *text*, checked before the document is parsed so
/// that no deep structure is ever built. It is larger than kMaxNestingDepth because the
/// "$tree" escape adds one object level per escaped tree; the semantic tree depth is checked
/// separately, against kMaxNestingDepth.
inline constexpr std::size_t kMaxTextDepth = 2 * kMaxNestingDepth + 2;

/// Encodes `tree`. `pretty` selects two-space indentation over the compact form.
///
/// Never throws and has no error channel (document 07 fixes the signature). A container
/// deeper than kMaxNestingDepth is written as null, exactly as the binary codec does.
/// If the JSON library fails to serialize at all (only std::bad_alloc can do that), the
/// result is the empty string, which decode() rejects — better than a silently empty tree.
[[nodiscard]] std::string encode(const Tree& tree, bool pretty);

/// Decodes text produced by encode(). Errors: Corrupt for malformed JSON, a root that is
/// not an object, a bad tag payload, invalid base64, or nesting past the limits.
[[nodiscard]] keel::base::Result<Tree> decode(std::string_view text);

/// True when the first non-whitespace character (after an optional UTF-8 BOM) is '{'. Cheap
/// sniff for readPreset(); it does not validate the document.
[[nodiscard]] bool looksLikeJson(std::string_view text) noexcept;

}  // namespace keel::state::json
