#pragma once

// Versioned upgrade of stored trees (docs/architecture/07, part C).
//
// Every module tree stores its `version`. Loading runs the registered steps from the stored
// version to the current one BEFORE Serializable::load() sees the tree, so load() only ever
// parses the layout the current build knows. Loading a version newer than the code knows is
// not a migration problem: it returns VersionTooNew and the product decides.
//
// Thread role: message thread only. Registration is not thread-safe; build the registry
// once, at start-up, before any load can run. Nothing here is real-time safe.

#include <keel/state/tree.hpp>

#include <keel/base/result.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace keel::state {

/// Registry of (moduleId, fromVersion) -> one-version-forward upgrade functions.
///
/// A step is a plain function pointer, not a std::function: migrations are stateless code,
/// and a function pointer keeps the registry copyable and free of allocation per entry.
class Migrations {
public:
    /// Upgrades a tree from version `fromVersion` to `fromVersion + 1`, in place.
    using Step = void (*)(Tree&);

    /// Registers the step that migrates `moduleId` from `fromVersion` to `fromVersion + 1`.
    ///
    /// Registering the same (moduleId, fromVersion) twice REPLACES the earlier step; the
    /// specification in document 07 does not say what should happen, and replacing keeps
    /// `add` total (its signature has no error channel). A null step or module id is
    /// ignored.
    void add(const char* moduleId, std::uint32_t fromVersion, Step step);

    /// True when a step for exactly that module and version is registered.
    [[nodiscard]] bool has(const char* moduleId, std::uint32_t fromVersion) const noexcept;

    /// Applies steps `from`, `from + 1`, ... `to - 1` in order.
    ///
    /// - `from == to`: nothing to do, ok().
    /// - `from > to` (the stored version is newer than the target): VersionTooNew.
    /// - a step missing anywhere in the chain: Unsupported, naming the gap.
    /// - null `moduleId`: InvalidArgument.
    ///
    /// The tree is migrated on a copy and swapped in only on success, so a failed
    /// migration leaves `tree` exactly as it was — a half-migrated tree is never handed
    /// back to a caller that then has to guess what happened.
    [[nodiscard]] keel::base::Status migrate(const char* moduleId, Tree& tree, std::uint32_t from,
                                       std::uint32_t to) const;

    [[nodiscard]] std::size_t size() const noexcept { return steps_.size(); }
    [[nodiscard]] bool empty() const noexcept { return steps_.empty(); }
    void clear() noexcept { steps_.clear(); }

private:
    struct Record {
        std::string moduleId;
        std::uint32_t fromVersion = 0;
        Step step = nullptr;
    };

    [[nodiscard]] Step find(std::string_view moduleId, std::uint32_t fromVersion) const noexcept;

    std::vector<Record> steps_;
};

}  // namespace keel::state
