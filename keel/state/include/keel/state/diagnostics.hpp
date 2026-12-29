#pragma once

// Non-fatal load reports: "unknown key", "missing key", "wrong type".
//
// Document 07 part C, Rules: "Unknown keys are ignored and reported through a diagnostics
// list, never fatal. Missing keys take defaults." A load therefore never fails because a
// preset was written by a newer or older build; the product decides what, if anything, to
// show the user. Diagnostics carry no error code and never abort a load.
//
// Thread role: message thread only. Every operation allocates; nothing here is real-time
// safe (document 04).

#include <keel/state/tree.hpp>

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace keel::state {

enum class DiagnosticKind : std::uint8_t {
    UnknownKey = 0,  ///< the stored tree had a key the reader does not know; ignored
    MissingKey,      ///< the reader wanted a key that was absent; the default was used
    TypeMismatch,    ///< the key was present but held another type; the default was used
    OutOfRange,      ///< the key held an integer that does not fit the requested type
    Note,            ///< anything else worth telling the product about (a missing asset)
};

/// Stable lower-case name of a kind ("unknown-key", ...), with static storage.
[[nodiscard]] const char* toString(DiagnosticKind kind) noexcept;

/// One report. `path` is slash-separated from the root of the tree being read
/// ("granular/grains/size"); `detail` is a human-readable note, possibly empty.
struct Diagnostic {
    DiagnosticKind kind = DiagnosticKind::Note;
    std::string path;
    std::string detail;
};

/// Ordered list of reports produced while reading a tree.
///
/// The list is capped (kMaxEntries) so that a hostile file with a million unknown keys
/// cannot make the reader allocate without bound; truncated() then says reports were
/// dropped. Reporting is otherwise unconditional and cheap.
class Diagnostics {
public:
    /// Hard cap on retained reports.
    static constexpr std::size_t kMaxEntries = 1024;

    void report(DiagnosticKind kind, std::string_view path, std::string_view detail = {});
    void unknownKey(std::string_view path);
    void missingKey(std::string_view path);
    void typeMismatch(std::string_view path, ValueType expected, ValueType actual);
    void outOfRange(std::string_view path, std::string_view detail = {});

    [[nodiscard]] std::span<const Diagnostic> entries() const noexcept
    {
        return std::span<const Diagnostic>(entries_.data(), entries_.size());
    }
    [[nodiscard]] std::size_t size() const noexcept { return entries_.size(); }
    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
    [[nodiscard]] bool truncated() const noexcept { return truncated_; }

    /// Number of retained reports of one kind.
    [[nodiscard]] std::size_t count(DiagnosticKind kind) const noexcept;

    /// True when a report of that kind and exact path was retained. For tests and for
    /// products that react to one specific problem.
    [[nodiscard]] bool contains(DiagnosticKind kind, std::string_view path) const noexcept;

    void clear() noexcept;

private:
    std::vector<Diagnostic> entries_;
    bool truncated_ = false;
};

/// "a" + "b" -> "a/b"; an empty base yields the key alone.
[[nodiscard]] std::string joinPath(std::string_view base, std::string_view key);

/// The ValueType a Tree::get<T> reads. Used by Reader to tell "absent" from "wrong type".
template <class T>
[[nodiscard]] constexpr ValueType expectedValueType() noexcept
{
    using Bare = std::remove_cv_t<T>;
    if constexpr (std::same_as<Bare, bool>) {
        return ValueType::Bool;
    } else if constexpr (std::integral<Bare>) {
        return ValueType::Int;
    } else if constexpr (std::floating_point<Bare>) {
        return ValueType::Double;
    } else if constexpr (std::same_as<Bare, std::string>) {
        return ValueType::String;
    } else {
        static_assert(std::same_as<Bare, Blob>, "expectedValueType supports the Tree::get types");
        return ValueType::Blob;
    }
}

/// A shared empty tree, returned by Reader::child() when the child is absent. Never
/// modified.
[[nodiscard]] const Tree& emptyTree() noexcept;

/// Reads a tree while recording what happened: every key the caller asks for is marked
/// visited, and reportUnknownKeys() then reports everything that was never asked for. That
/// is the mechanism behind the "unknown keys are ignored and reported" rule; a Serializable
/// implementation reads through a Reader and calls reportUnknownKeys() at the end of
/// load().
///
/// A Reader borrows both the tree and the diagnostics list: both must outlive it.
class Reader {
public:
    Reader(const Tree& tree, Diagnostics& diagnostics, std::string_view path = {});

    /// Reads a required key. Absent -> MissingKey; present with another type ->
    /// TypeMismatch; an integer outside T's range -> OutOfRange. Always returns a usable
    /// value: `fallback` in every failing case.
    template <class T>
    [[nodiscard]] T get(std::string_view key, T fallback);

    /// Reads an optional key: absent is silent, a wrong type is still reported.
    template <class T>
    [[nodiscard]] T optional(std::string_view key, T fallback);

    /// Reader over the child tree at `key`. Absent or not-a-tree yields a reader over the
    /// shared empty tree (so every get() below it takes its default) and reports it.
    [[nodiscard]] Reader child(std::string_view key);

    /// As child(), but silent when the child is absent.
    [[nodiscard]] Reader optionalChild(std::string_view key);

    /// Marks a key as known without reading it, so reportUnknownKeys() ignores it.
    void markVisited(std::string_view key);

    [[nodiscard]] bool has(std::string_view key) const noexcept { return tree_->has(key); }
    [[nodiscard]] const Tree& tree() const noexcept { return *tree_; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }
    [[nodiscard]] Diagnostics& diagnostics() const noexcept { return *diagnostics_; }

    /// Reports every key that was never visited as UnknownKey. Call once, at the end of a
    /// load. Nested trees are not descended into: each Reader reports its own level.
    void reportUnknownKeys() const;

private:
    Reader child(std::string_view key, bool required);
    [[nodiscard]] const Value* lookup(std::string_view key, bool required, ValueType expected);

    const Tree* tree_;
    Diagnostics* diagnostics_;
    std::string path_;
    std::vector<bool> visited_;
};

// --- template definitions ---------------------------------------------------------------

template <class T>
T Reader::get(std::string_view key, T fallback)
{
    const Value* value = lookup(key, true, expectedValueType<T>());
    if (value == nullptr) {
        return fallback;
    }
    T result = tree_->get<T>(key, fallback);
    if constexpr (std::integral<std::remove_cv_t<T>> && !std::same_as<std::remove_cv_t<T>, bool>) {
        if (const std::int64_t* stored = value->asInt()) {
            if (!detail::fitsIn<std::remove_cv_t<T>>(*stored)) {
                diagnostics_->outOfRange(joinPath(path_, key), "integer does not fit the requested type");
            }
        }
    }
    return result;
}

template <class T>
T Reader::optional(std::string_view key, T fallback)
{
    const Value* value = lookup(key, false, expectedValueType<T>());
    if (value == nullptr) {
        return fallback;
    }
    return tree_->get<T>(key, fallback);
}

}  // namespace keel::state
