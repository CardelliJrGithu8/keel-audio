#pragma once

// The immutable, ordered collection of parameter descriptors
// (docs/architecture/07-interfaces-param-state.md, Part A "Descriptors and layouts").
//
// A product builds one Table at construction through `Table::Builder` and hands it to every
// `Pipeline`. After `build()` the Table never changes, which is what lets the audio thread
// read it without synchronisation: `size()`, `at()` and `indexOf()` are noexcept, allocation
// free and read nothing but the object's own storage.
//
// LOOKUP COST. `indexOf` is a binary search over a table sorted by id hash, built once by the
// builder: O(log n) with one bounded text comparison on a hash hit. `ValueStore` resolves its
// ids at construction, but the engine bridges resolve them per tick, so the cost matters.
//
// STORAGE. The specs live in heap vectors allocated by `build()` on the message thread.
// Reading them allocates nothing. `kMaxParams` caps a table at 1024 parameters because the
// value snapshots the pipeline publishes to the UI (`params::Snapshot`) are fixed-size arrays
// that pass through an `rt::Mailbox` by copy, so they cannot size themselves from the table.

#include <keel/base/assert.hpp>
#include <keel/params/spec.hpp>

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace keel::params {

/// Largest number of parameters in one Table. Compile-time, because value snapshots published
/// to the UI are fixed-size arrays (document 07: "MaxParams is a compile-time cap (e.g. 1024)
/// so snapshots are fixed-size"). Raising it costs 4 bytes per parameter per snapshot buffer.
inline constexpr std::uint32_t kMaxParams = 1024;

/// Largest number of parameter groups in one Table. One group per parameter is already absurd,
/// and the cap keeps every group index inside `Spec::group`'s 16 bits with room to spare.
inline constexpr std::uint32_t kMaxGroups = 1024;

/// Immutable ordered collection of `Spec`s with id lookup and named groups.
///
/// Thread roles: built on the message thread; read from any thread afterwards. `size()`, `at()`,
/// `indexOf()`, `descriptors()` and `groupNames()` are audio-thread entry points: noexcept,
/// allocation free, lock free, bounded, and dependent on no global state.
///
/// Allocation: `Builder::build()` allocates. Copying a Table allocates (message thread only);
/// moving does not. Nothing else here allocates.
///
/// Preconditions: `at(index)` requires index < size(), checked with KEEL_ASSERT.
///
/// Lifetime: a Table holds the `const char*`s the descriptors were built from; it copies no
/// characters. Every id text, name, unit and enum label must outlive the Table - use literals.
class Table {
public:
    /// Collects descriptors and groups, then freezes them into a Table.
    ///
    /// Thread role: message thread, construction time. Allocates freely.
    class Builder {
    public:
        /// Why `tryAdd` refused a descriptor.
        enum class AddResult : std::uint8_t {
            Added,              ///< Accepted.
            InvalidDescriptor,  ///< `isValid(descriptor)` is false: see descriptor.h.
            DuplicateId,        ///< An id with the same text is already in the layout.
            HashCollision,      ///< A DIFFERENT id text hashes to the same 32 bits. See below.
            Full,               ///< The layout already holds `kMaxParams` parameters.
        };

        /// Starts a group: every descriptor added afterwards is stamped with its index. Reusing
        /// a name returns to that group rather than creating a second one with the same name; a
        /// null name means the unnamed group "". Adding a descriptor before any `group()` call
        /// puts it in group 0, which is then created with an empty name, so `descriptor.group`
        /// always indexes `groupNames()`.
        Builder& group(const char* name);

        /// Adds a descriptor, asserting that it is well formed and that its id is new. In a
        /// build with assertions disabled a refused descriptor is simply not added, so a
        /// release build degrades to a missing parameter rather than to an ambiguous lookup.
        Builder& add(const Spec& descriptor);

        /// `add` without the assertion, reporting why a descriptor was refused. This is the
        /// entry point for tooling and tests that want to observe rejection instead of aborting.
        AddResult tryAdd(const Spec& descriptor);

        /// Parameters accepted so far.
        [[nodiscard]] std::uint32_t size() const noexcept;

        /// Groups declared so far.
        [[nodiscard]] std::uint32_t groupCount() const noexcept;

        /// True when an id with this text has already been added.
        [[nodiscard]] bool contains(Id id) const noexcept;

        /// Freezes what has been collected. The builder stays usable afterwards, so a product
        /// may build a base layout and then extend it.
        [[nodiscard]] Table build() const;

    private:
        std::vector<Spec> descriptors_;
        std::vector<const char*> groups_;
        std::uint16_t currentGroup_ = 0;
    };

    /// An empty layout: size() == 0, every lookup fails.
    Table() = default;

    [[nodiscard]] std::uint32_t size() const noexcept
    {
        return static_cast<std::uint32_t>(descriptors_.size());
    }

    [[nodiscard]] bool empty() const noexcept { return descriptors_.empty(); }

    /// Spec at `index`. Precondition: index < size().
    [[nodiscard]] const Spec& at(std::uint32_t index) const noexcept
    {
        KEEL_EXPECT(index < size() && "Table::at index out of range");
        return descriptors_[static_cast<std::size_t>(index)];
    }

    /// All descriptors in layout order.
    [[nodiscard]] std::span<const Spec> descriptors() const noexcept
    {
        return std::span<const Spec>(descriptors_.data(), descriptors_.size());
    }

    /// Index of the parameter with this id, or nullopt. O(log n): a binary search over the hash
    /// table plus one bounded text comparison, so a 32-bit collision between the queried id and
    /// a layout entry yields nullopt rather than the wrong parameter.
    [[nodiscard]] std::optional<std::uint32_t> indexOf(Id id) const noexcept
    {
        return findByHash(id.hash, id.view());
    }

    /// Index of the parameter whose id TEXT is `idText`, or nullopt. Same cost as `indexOf(Id)`
    /// plus the hash of the text. This is the entry point for state loading, which keys
    /// parameters by id text (document 07, Part C) and has no compile-time id to hand.
    [[nodiscard]] std::optional<std::uint32_t> indexOf(std::string_view idText) const noexcept
    {
        return findByHash(hashIdText(idText), idText);
    }

    /// Group names in index order; `Spec::group` indexes into this. Empty only when the
    /// layout is empty.
    [[nodiscard]] std::span<const char* const> groupNames() const noexcept
    {
        return std::span<const char* const>(groups_.data(), groups_.size());
    }

    /// Name of group `group`, or "" when the index is out of range.
    [[nodiscard]] const char* groupName(std::uint16_t group) const noexcept
    {
        const std::size_t index = static_cast<std::size_t>(group);
        return index < groups_.size() ? groups_[index] : "";
    }

private:
    /// One row of the hash-sorted lookup table.
    struct Lookup {
        std::uint32_t hash = 0;
        std::uint32_t index = 0;
    };

    Table(std::vector<Spec> descriptors, std::vector<const char*> groups,
           std::vector<Lookup> lookup)
        : descriptors_(std::move(descriptors)), groups_(std::move(groups)), lookup_(std::move(lookup))
    {
    }

    /// Binary search over `lookup_` (sorted by hash, hashes unique because the builder rejects
    /// both duplicates and collisions), then one bounded text comparison. Hand-written rather
    /// than std::lower_bound so that the header pulls in no algorithm machinery and the
    /// audio-thread cost is obvious: ceil(log2(n)) + 1 comparisons.
    [[nodiscard]] std::optional<std::uint32_t> findByHash(std::uint32_t hash,
                                                          std::string_view idText) const noexcept
    {
        std::size_t low = 0;
        std::size_t high = lookup_.size();
        while (low < high) {
            const std::size_t mid = low + (high - low) / 2;
            const std::uint32_t midHash = lookup_[mid].hash;
            if (midHash < hash) {
                low = mid + 1;
            } else if (midHash > hash) {
                high = mid;
            } else {
                const std::uint32_t index = lookup_[mid].index;
                const Id& found = descriptors_[static_cast<std::size_t>(index)].id;
                return found.view() == idText ? std::optional<std::uint32_t>(index) : std::nullopt;
            }
        }
        return std::nullopt;
    }

    std::vector<Spec> descriptors_;
    std::vector<const char*> groups_;
    std::vector<Lookup> lookup_;
};

}  // namespace keel::params
