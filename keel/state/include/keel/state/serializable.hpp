#pragma once

// The interface a module implements to be persisted, plus the version handling every
// caller would otherwise repeat (docs/architecture/07, part C).
//
// Thread role: message thread only. save() and load() run while the audio thread is
// running; they must never touch audio-thread state directly — a product captures
// message-side copies and publishes new structures through RtExchange (document 04).

#include <keel/state/diagnostics.hpp>
#include <keel/state/migrations.hpp>
#include <keel/state/tree.hpp>

#include <keel/base/result.hpp>

#include <cstdint>
#include <string_view>

namespace keel::state {

/// Identity and current layout version of a persisted module.
///
/// `moduleId` is a stable text id ("granular", "params"); it is the key the module's tree
/// gets inside Preset::modules and the key migrations are registered under. It must point
/// at static storage: Schema is copied freely and never owns memory.
struct Schema {
    const char* moduleId = "";
    std::uint32_t version = 0;
};

/// The key each module tree stores its layout version under.
inline constexpr std::string_view kVersionKey = "version";

/// Anything that can write itself into a tree and read itself back.
class Serializable {
public:
    virtual ~Serializable() = default;

    [[nodiscard]] virtual Schema schema() const = 0;

    /// Writes the current state into `out`. `out` is the module's own subtree; the version
    /// key is written by saveModule(), not by save().
    virtual void save(Tree& out) const = 0;

    /// Reads state back. `in` has already been migrated to schema().version, so load()
    /// only ever parses the current layout. Unknown keys must be ignored (report them
    /// through a Reader); missing keys must take defaults. Returning an error is reserved
    /// for input that cannot be applied at all.
    [[nodiscard]] virtual keel::base::Status load(const Tree& in) = 0;

protected:
    Serializable() = default;
    Serializable(const Serializable&) = default;
    Serializable(Serializable&&) = default;
    Serializable& operator=(const Serializable&) = default;
    Serializable& operator=(Serializable&&) = default;
};

/// Writes `module`'s current version into `out` (as the first key) and then its state.
void saveModule(const Serializable& module, Tree& out);

/// Brings a stored module tree up to `schema.version`.
///
/// - no `version` key, or one that is not an integer: Corrupt. Every module tree written by
///   saveModule() has one; a tree without it cannot be interpreted safely, and guessing a
///   version is how state gets silently mangled.
/// - stored version > schema.version: VersionTooNew (the product refuses, or offers to load
///   what it can).
/// - a gap in the migration chain: Unsupported.
///
/// On success `tree` is migrated and its version key updated. On failure `tree` is
/// unchanged.
[[nodiscard]] keel::base::Status migrateToSchema(const Migrations& migrations, const Schema& schema, Tree& tree);

/// migrateToSchema() followed by `target.load()`. `stored` is not modified; the migrated
/// copy is what load() sees.
[[nodiscard]] keel::base::Status loadModule(const Migrations& migrations, Serializable& target, const Tree& stored);

}  // namespace keel::state
