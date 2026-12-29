#pragma once

// Stable parameter identity (docs/architecture/07-interfaces-param-state.md, Part A
// "Descriptors and layouts"; docs/architecture/02-modules.md, `param`).
//
// An Id pairs a human-written text key with the 32-bit FNV-1a hash of that text, computed at
// compile time by `Id::of`. The TEXT is the identity of record: state stores parameter values
// keyed by id text (document 07, Part C, "Parameters are stored by id text"), so a parameter
// may be renamed, regrouped, re-ranged or moved in the layout without breaking a preset - only
// changing its id text does that.
//
// SCHEMA IMPACT OF THE HASH FUNCTION. The hash is the numeric identity every consumer derives
// from the text: `Table` sorts and searches by it, and host adapters use it as the stable
// numeric parameter id a DAW writes into its own session file (VST3 `ParamID`, AU
// `AudioUnitParameterID`). Nothing the framework writes contains the hash, but a saved DAW
// session binds its automation lanes to it. Changing the hash function - the algorithm, the
// seed, the prime, the byte order, or the character range hashed - therefore silently
// re-points every automation lane in every saved session and is a SCHEMA CHANGE: it needs a
// decision-log entry (docs/architecture/11-decisions.md), a framework major version bump and a
// migration note. Treat the three constants below as frozen.
//
// COLLISIONS. 32 bits is not collision free. Two different id texts whose hashes coincide are
// the one real hazard, and it is caught where it can be caught: `Table::Builder::add` compares
// text as well as hash and rejects a colliding pair (see layout.h). Comparison of two Ids also
// compares text, so a stray collision can never make two different parameters compare equal.

#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <type_traits>

namespace keel::params {

/// FNV-1a 32-bit offset basis. Frozen: see the schema note above.
inline constexpr std::uint32_t kIdHashSeed = 2166136261u;

/// FNV-1a 32-bit prime. Frozen: see the schema note above.
inline constexpr std::uint32_t kIdHashPrime = 16777619u;

/// Longest id text the framework supports. `Id::of` hashes the whole text whatever its length,
/// but the run-time text comparison used by `Table` stops after kMaxIdTextLength + 1 characters
/// so that it stays a bounded loop on the audio thread. Within the limit that comparison is
/// therefore EXACT, terminator included; only two ids that both exceed it and agree over their
/// first kMaxIdTextLength + 1 characters compare equal without being equal. `isValid(Spec)`
/// rejects an over-long id text and `Table::Builder` refuses the descriptor, so the ambiguity
/// cannot arise inside a built layout.
inline constexpr std::size_t kMaxIdTextLength = 64;

/// FNV-1a over the bytes of a NUL-terminated string; a null pointer hashes as the empty string.
/// constexpr, allocation free, no global state.
[[nodiscard]] constexpr std::uint32_t hashIdText(const char* text) noexcept
{
    std::uint32_t hash = kIdHashSeed;
    if (text != nullptr) {
        for (std::size_t i = 0; text[i] != '\0'; ++i) {
            hash ^= static_cast<std::uint32_t>(static_cast<unsigned char>(text[i]));
            hash *= kIdHashPrime;
        }
    }
    return hash;
}

/// FNV-1a over the bytes of a view. Identical to the pointer overload for the same characters,
/// including embedded NULs being hashed rather than terminating (a view has an explicit size).
[[nodiscard]] constexpr std::uint32_t hashIdText(std::string_view text) noexcept
{
    std::uint32_t hash = kIdHashSeed;
    for (const char c : text) {
        hash ^= static_cast<std::uint32_t>(static_cast<unsigned char>(c));
        hash *= kIdHashPrime;
    }
    return hash;
}

namespace detail {

/// strcmp restricted to kMaxIdTextLength + 1 characters, so the loop is bounded for audio-thread
/// use. Null is ordered before every non-null string and equal to itself. Ordering is over
/// unsigned char values, hence identical on platforms with a signed `char`.
[[nodiscard]] constexpr int compareIdText(const char* lhs, const char* rhs) noexcept
{
    // Comparing pointers to two distinct string literals is not a constant expression, so the
    // shortcut is taken at run time only; constant evaluation compares the characters.
    if (!std::is_constant_evaluated() && lhs == rhs) {
        return 0;
    }
    if (lhs == nullptr) {
        return -1;
    }
    if (rhs == nullptr) {
        return 1;
    }
    for (std::size_t i = 0; i <= kMaxIdTextLength; ++i) {
        const unsigned char a = static_cast<unsigned char>(lhs[i]);
        const unsigned char b = static_cast<unsigned char>(rhs[i]);
        if (a != b) {
            return (a < b) ? -1 : 1;
        }
        if (a == 0) {
            return 0;
        }
    }
    return 0;
}

/// True when two id texts are equal within the bounded comparison above.
[[nodiscard]] constexpr bool equalIdText(const char* lhs, const char* rhs) noexcept
{
    return compareIdText(lhs, rhs) == 0;
}

/// Length of a NUL-terminated string, stopping at `limit` characters (so the result saturates
/// at `limit` rather than scanning an unbounded string). Null is length 0.
[[nodiscard]] constexpr std::size_t boundedLength(const char* text, std::size_t limit) noexcept
{
    if (text == nullptr) {
        return 0;
    }
    std::size_t length = 0;
    while (length < limit && text[length] != '\0') {
        ++length;
    }
    return length;
}

}  // namespace detail

/// Stable identity of a parameter: the text plus its compile-time hash.
///
/// Thread roles: none of its own. Every member is constexpr, allocation free, branch bounded
/// and independent of global state, so an Id may be compared and copied from the audio thread.
///
/// Lifetime: `text` is not owned. It must point at storage that outlives every Id copied from
/// it - in practice a string literal, which is what `Id::of` requires. Copying an Id copies the
/// pointer, not the characters.
///
/// Object semantics: aggregate, trivially copyable, equality comparable and totally ordered
/// (by hash, then by text), hashable through std::hash.
struct Id {
    /// FNV-1a of `text`. See the schema note at the top of this header before changing how it
    /// is computed.
    std::uint32_t hash = kIdHashSeed;

    /// Non-owning pointer to a NUL-terminated string literal. Never null for an Id built by
    /// `of` or `fromText`; a default-constructed Id holds the empty string.
    const char* text = "";

    /// The only supported way to build an id in product code: `consteval`, so the text must be
    /// a compile-time constant (a string literal) and the hash can never be computed at run
    /// time by accident.
    ///
    ///     static constexpr Id kGain = Id::of("granular.gain");
    [[nodiscard]] static consteval Id of(const char* idText) { return Id{hashIdText(idText), idText}; }

    /// Run-time construction, for the message thread only: resolving an id text read from a
    /// preset or from a host, where the text is not a compile-time constant. The caller keeps
    /// ownership of the characters and must keep them alive for as long as the Id is used;
    /// prefer `Table::indexOf(std::string_view)` which copies nothing and keeps no pointer.
    [[nodiscard]] static constexpr Id fromText(const char* idText) noexcept
    {
        return Id{hashIdText(idText), idText};
    }

    /// The text as a view; an empty view when `text` is null.
    [[nodiscard]] constexpr std::string_view view() const noexcept
    {
        return text != nullptr ? std::string_view(text) : std::string_view();
    }

    /// True when the text is null or empty. An empty id is never valid in a Table.
    [[nodiscard]] constexpr bool empty() const noexcept { return text == nullptr || text[0] == '\0'; }

    /// Characters in the text, saturating at kMaxIdTextLength (so the scan stays bounded).
    [[nodiscard]] constexpr std::size_t length() const noexcept
    {
        return detail::boundedLength(text, kMaxIdTextLength + 1);
    }

    /// Equality compares the hash AND the text, so a 32-bit hash collision between two
    /// different texts can never make two parameters compare equal.
    [[nodiscard]] friend constexpr bool operator==(const Id& lhs, const Id& rhs) noexcept
    {
        return lhs.hash == rhs.hash && detail::equalIdText(lhs.text, rhs.text);
    }

    /// Total order: by hash first (so a sorted table can be binary searched on the hash alone),
    /// then by text. Consistent with operator==.
    [[nodiscard]] friend constexpr std::strong_ordering operator<=>(const Id& lhs, const Id& rhs) noexcept
    {
        if (lhs.hash != rhs.hash) {
            return lhs.hash <=> rhs.hash;
        }
        return detail::compareIdText(lhs.text, rhs.text) <=> 0;
    }
};

}  // namespace keel::params

/// std::hash over the precomputed FNV-1a hash, so params::Id works in unordered containers on
/// the message thread. Consistent with operator== up to the 32-bit collision the equality
/// operator resolves by text.
template <>
struct std::hash<keel::params::Id> {
    [[nodiscard]] std::size_t operator()(const keel::params::Id& id) const noexcept
    {
        return static_cast<std::size_t>(id.hash);
    }
};
