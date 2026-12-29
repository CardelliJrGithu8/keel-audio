#pragma once

// The typed, ordered value tree that every preset, host chunk and module state is made of
// (docs/architecture/07-interfaces-param-state.md, part C; docs/architecture/02, "state").
//
// Thread role: MESSAGE THREAD ONLY. Value and Tree own heap memory (std::string,
// std::vector, deep-copied children), so every operation here may allocate, and none of it
// is real-time safe. Nothing in the state module is ever called from process(), reset() or
// a worker job (document 04, rule 1).

#include <keel/state/blob.hpp>

#include <keel/base/function_ref.hpp>

#include <cmath>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace keel::state {

class Tree;
class Value;

/// Positional sequence of values. Heterogeneous: entries need not share a type.
using Array = std::vector<Value>;

/// Discriminator of Value. The numeric values are part of the binary codec's on-disk tag
/// space (see binary_codec.h) and must never be renumbered; new types are appended.
// GCC before 14 says ValueType::Array shadows the alias above; a scoped enumerator is only ever named
// through its enum, so nothing is hidden.
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wshadow"
#endif
enum class ValueType : std::uint8_t {
    Null = 0,
    Bool = 1,
    Int = 2,     ///< std::int64_t
    Double = 3,  ///< IEEE-754 binary64, including non-finite values
    String = 4,  ///< std::string; UTF-8 by convention, but any byte sequence is preserved
    Blob = 5,
    Array = 6,
    Tree = 7,
};
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

/// Number of ValueType alternatives; the binary decoder rejects tags at or above it.
inline constexpr std::size_t kValueTypeCount = 8;

/// Maximum nesting of trees and arrays that either codec will produce or accept, counting
/// the root tree as level 1.
///
/// Both decoders parse recursively, so an unbounded limit is a stack overflow waiting for a
/// hostile file; 64 is far beyond anything a preset needs (module / section / group / item
/// is four). Encoders clamp to it as well: a container at the limit is written as NULL,
/// which keeps encoding total (neither encode() can report an error) and guarantees that
/// everything this module writes, this module can read back. Use treeDepth() before encoding
/// if losing such a subtree would matter.
inline constexpr std::size_t kMaxNestingDepth = 64;

/// Stable lower-case name of a type ("null", "bool", "int", ...), with static storage.
[[nodiscard]] const char* toString(ValueType type) noexcept;

/// One node of the tree: null, bool, int64, double, string, blob, array or child tree.
///
/// Copying deep-copies arrays and child trees. Moving is cheap and leaves the source null.
/// Typed access is through the `asX()` accessors, which return nullptr on a type mismatch
/// rather than throwing or asserting — the module compiles without exceptions or RTTI, and
/// a wrong type in a preset file is data, not a programming error.
class Value {
public:
    /// A null value. Reading a key that holds null gives the caller's fallback.
    Value() noexcept;
    ~Value();
    Value(const Value& other);
    Value(Value&& other) noexcept;
    Value& operator=(const Value& other);
    Value& operator=(Value&& other) noexcept;

    Value(bool value) noexcept;                    // NOLINT(google-explicit-constructor)
    Value(std::string value);                      // NOLINT(google-explicit-constructor)
    Value(std::string_view value);                 // NOLINT(google-explicit-constructor)
    Value(const char* value);                      // NOLINT(google-explicit-constructor)
    Value(state::Blob value);                      // NOLINT(google-explicit-constructor)
    Value(state::Array value);                     // NOLINT(google-explicit-constructor)
    Value(state::Tree value);                      // NOLINT(google-explicit-constructor)

    /// Any integer type other than bool is stored as int64. Conversion is a plain static
    /// cast: a value above INT64_MAX in a uint64 wraps, which is why the tree stores int64.
    template <class T>
        requires(std::integral<T> && !std::same_as<std::remove_cv_t<T>, bool>)
    Value(T value) noexcept  // NOLINT(google-explicit-constructor)
        : storage_(std::in_place_type<std::int64_t>, static_cast<std::int64_t>(value))
    {
    }

    /// Any floating-point type is stored as double. float widens exactly.
    template <class T>
        requires std::floating_point<T>
    Value(T value) noexcept  // NOLINT(google-explicit-constructor)
        : storage_(std::in_place_type<double>, static_cast<double>(value))
    {
    }

    [[nodiscard]] ValueType type() const noexcept;
    [[nodiscard]] bool isNull() const noexcept;

    /// Typed access. Each returns nullptr when the value holds a different type, so
    /// `if (const auto* n = v.asInt())` is the idiomatic read. The pointer is valid until
    /// the value is modified, moved or destroyed.
    [[nodiscard]] const bool* asBool() const noexcept;
    [[nodiscard]] const std::int64_t* asInt() const noexcept;
    [[nodiscard]] const double* asDouble() const noexcept;
    [[nodiscard]] const std::string* asString() const noexcept;
    [[nodiscard]] const state::Blob* asBlob() const noexcept;
    [[nodiscard]] const state::Array* asArray() const noexcept;
    [[nodiscard]] const state::Tree* asTree() const noexcept;
    [[nodiscard]] state::Array* asArray() noexcept;
    [[nodiscard]] state::Tree* asTree() noexcept;

    /// Deep equality. Values of different types are never equal (2 and 2.0 differ); trees
    /// compare as Tree::operator== does, so key order matters.
    [[nodiscard]] bool operator==(const Value& other) const;

private:
    // Array and Tree are held behind a pointer because Value is one of their members: the
    // type is recursive. Every special member is out of line so that this variant's
    // destructor is instantiated only where Tree is complete.
    using Storage = std::variant<std::monostate, bool, std::int64_t, double, std::string, state::Blob,
                                 std::unique_ptr<state::Array>, std::unique_ptr<state::Tree>>;
    Storage storage_;
};

/// Ordered map from key to Value: the unit of persistence.
///
/// Insertion order is preserved and is part of the tree's identity: it survives both
/// codecs, forEach() visits in it, and operator== compares it. Re-setting an existing key
/// keeps that key's original position. Lookup is a linear scan (presets hold tens to a few
/// hundred keys per node); nothing here is a hot path.
///
/// Keys are arbitrary byte strings, may not be empty, and are compared exactly. Setting an
/// empty key is ignored.
class Tree {
public:
    struct Entry {
        std::string key;
        Value value;
    };

    Tree() = default;
    Tree(const Tree&) = default;
    Tree(Tree&&) noexcept = default;
    Tree& operator=(const Tree&) = default;
    Tree& operator=(Tree&&) noexcept = default;
    ~Tree() = default;

    /// Reads `key` as T, returning `fallback` when the key is absent, holds null, or holds
    /// a different type. Supported T: bool, any integer type, float, double, std::string and
    /// Blob. A value stored out of T's range also yields the fallback, so a narrowing read
    /// can never wrap silently or convert out of range (which for float would be undefined
    /// behaviour).
    ///
    /// Type conversion is deliberately NOT performed: a key stored as int is not readable
    /// as double. Store what you mean; the codecs preserve the distinction (see the
    /// int/double note in json_codec.h).
    template <class T>
    [[nodiscard]] T get(std::string_view key, T fallback) const;

    /// Writes `key`, replacing any existing value and keeping its position. Integers are
    /// stored as int64, floating-point values as double, `const char*`/string_view as
    /// string. Passing a Value, Blob, Array or Tree stores it directly.
    template <class T>
    void set(std::string_view key, T value);

    /// Writes an already-built Value. `set()` funnels here.
    void setValue(std::string_view key, Value value);

    [[nodiscard]] bool has(std::string_view key) const noexcept;

    /// Removes `key` if present; keys after it keep their relative order.
    void erase(std::string_view key);

    /// Returns the child tree at `key`, creating an empty one when the key is absent OR
    /// holds a value that is not a tree (the old value is discarded). Use findChild() to
    /// read without mutating.
    [[nodiscard]] Tree& child(std::string_view key);

    /// Returns the array at `key` with the same create-or-replace rule as child().
    [[nodiscard]] Array& array(std::string_view key);

    [[nodiscard]] const Tree* findChild(std::string_view key) const noexcept;
    [[nodiscard]] Tree* findChild(std::string_view key) noexcept;
    [[nodiscard]] const Array* findArray(std::string_view key) const noexcept;
    [[nodiscard]] Array* findArray(std::string_view key) noexcept;

    /// Raw access to the stored value; nullptr when the key is absent.
    [[nodiscard]] const Value* find(std::string_view key) const noexcept;
    [[nodiscard]] Value* find(std::string_view key) noexcept;

    /// Visits every entry once, in insertion order. The callback must not modify the tree.
    void forEach(keel::base::FunctionRef<void(std::string_view, const Value&)> visitor) const;

    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
    void clear() noexcept { entries_.clear(); }

    /// Positional access, for codecs and tests that care about order.
    /// Precondition: index < size().
    [[nodiscard]] std::string_view keyAt(std::size_t index) const noexcept;
    [[nodiscard]] const Value& valueAt(std::size_t index) const noexcept;

    /// Deep equality INCLUDING key order: two trees holding the same entries in a
    /// different insertion order are not equal. That is what makes the codec round-trip
    /// tests meaningful, since both codecs preserve order.
    [[nodiscard]] bool operator==(const Tree& other) const;

private:
    [[nodiscard]] Value* findMutable(std::string_view key) noexcept;

    std::vector<Entry> entries_;
};

/// Nesting depth of `tree`, counting the root as 1 and descending through both child trees
/// and arrays. Stops at `limit` and returns `limit` for anything at least that deep, so it
/// is safe (bounded recursion) on a tree built in memory that is deeper than any codec
/// accepts. `treeDepth(t, kMaxNestingDepth + 1) > kMaxNestingDepth` is the encodability
/// test.
[[nodiscard]] std::size_t treeDepth(const Tree& tree, std::size_t limit) noexcept;

// --- template definitions ---------------------------------------------------------------

namespace detail {

/// True when the stored int64 is representable in T. Written without std::in_range because
/// that excludes the character types, and without implicit conversions because the
/// framework builds with -Wconversion -Wsign-conversion as errors.
template <class T>
[[nodiscard]] constexpr bool fitsIn(std::int64_t stored) noexcept
{
    if constexpr (std::is_signed_v<T>) {
        return stored >= static_cast<std::int64_t>(std::numeric_limits<T>::min()) &&
               stored <= static_cast<std::int64_t>(std::numeric_limits<T>::max());
    } else {
        return stored >= 0 &&
               static_cast<std::uint64_t>(stored) <= static_cast<std::uint64_t>(std::numeric_limits<T>::max());
    }
}

}  // namespace detail

template <class T>
T Tree::get(std::string_view key, T fallback) const
{
    using Bare = std::remove_cv_t<T>;
    static_assert(!std::is_reference_v<T>, "Tree::get returns by value; T cannot be a reference");
    static_assert(std::same_as<Bare, bool> || std::integral<Bare> || std::same_as<Bare, float> ||
                      std::same_as<Bare, double> || std::same_as<Bare, std::string> ||
                      std::same_as<Bare, Blob>,
                  "Tree::get supports bool, integers, float, double, std::string and Blob; "
                  "use findChild()/findArray()/find() for trees, arrays and raw values");

    const Value* value = find(key);
    if (value == nullptr) {
        return fallback;
    }
    if constexpr (std::same_as<Bare, bool>) {
        if (const bool* stored = value->asBool()) {
            return *stored;
        }
    } else if constexpr (std::integral<Bare>) {
        if (const std::int64_t* stored = value->asInt()) {
            if (detail::fitsIn<Bare>(*stored)) {
                return static_cast<T>(*stored);
            }
        }
    } else if constexpr (std::floating_point<Bare>) {
        if (const double* stored = value->asDouble()) {
            if constexpr (std::same_as<Bare, float>) {
                // Converting a finite double that float cannot represent is undefined
                // behaviour, so an out-of-range read takes the fallback like any other
                // value that does not fit. The infinities and NaN convert fine.
                constexpr double limit = static_cast<double>(std::numeric_limits<float>::max());
                if (std::isfinite(*stored) && (*stored < -limit || *stored > limit)) {
                    return fallback;
                }
            }
            return static_cast<T>(*stored);
        }
    } else if constexpr (std::same_as<Bare, std::string>) {
        if (const std::string* stored = value->asString()) {
            return *stored;
        }
    } else {
        if (const Blob* stored = value->asBlob()) {
            return *stored;
        }
    }
    return fallback;
}

template <class T>
void Tree::set(std::string_view key, T value)
{
    using Bare = std::remove_cv_t<T>;
    if constexpr (std::same_as<Bare, bool>) {
        setValue(key, Value(value));
    } else if constexpr (std::integral<Bare>) {
        setValue(key, Value(static_cast<std::int64_t>(value)));
    } else if constexpr (std::floating_point<Bare>) {
        setValue(key, Value(static_cast<double>(value)));
    } else {
        setValue(key, Value(std::move(value)));
    }
}

}  // namespace keel::state
